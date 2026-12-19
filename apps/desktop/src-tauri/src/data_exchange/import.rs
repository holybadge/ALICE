use super::archive::{content_sha256, read_manifest, sha256_file, valid_image_id, valid_sha256};
use super::tags::{
    apply_metadata, imported_tag_details, load_tag_details, tag_details, tag_details_from_response,
    TagApplyMode,
};
use super::{
    request, ExchangeFailure, ExchangeResult, FailureStage, ImportPreview, ImportSource, ItemError,
    Manifest, TagConflictPolicy, TaggerpackConflict, FORMAT, MAX_FAILURE_DETAILS, MAX_IMAGES,
    PACK_VERSION, PACK_VERSION_V2, VERSION,
};
use crate::BackendHandle;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::{
    collections::{HashMap, HashSet},
    fs::File,
    path::{Path, PathBuf},
    sync::mpsc,
    thread,
    time::UNIX_EPOCH,
};

const HASH_CACHE_VERSION: u32 = 1;
const MAX_HASH_CACHE_ENTRIES: usize = 500_000;

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
struct HashCacheEntry {
    size: u64,
    mtime_ms: u64,
    sha256: String,
}

#[derive(Debug, Default, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
struct HashCacheFile {
    version: u32,
    entries: HashMap<String, HashCacheEntry>,
}

fn file_stat_fingerprint(path: &Path) -> Option<(u64, u64)> {
    let meta = std::fs::metadata(path).ok()?;
    if !meta.is_file() {
        return None;
    }
    let mtime_ms = meta
        .modified()
        .ok()
        .and_then(|t| t.duration_since(UNIX_EPOCH).ok())
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);
    Some((meta.len(), mtime_ms))
}

fn load_hash_cache(cache_path: &Path) -> HashMap<String, HashCacheEntry> {
    let Ok(bytes) = std::fs::read(cache_path) else {
        return HashMap::new();
    };
    let Ok(parsed) = serde_json::from_slice::<HashCacheFile>(&bytes) else {
        return HashMap::new();
    };
    if parsed.version != HASH_CACHE_VERSION {
        return HashMap::new();
    }
    parsed
        .entries
        .into_iter()
        .filter(|(_, entry)| valid_sha256(&entry.sha256))
        .collect()
}

fn save_hash_cache(cache_path: &Path, entries: HashMap<String, HashCacheEntry>) {
    if entries.len() > MAX_HASH_CACHE_ENTRIES {
        return;
    }
    let payload = HashCacheFile {
        version: HASH_CACHE_VERSION,
        entries,
    };
    let Ok(bytes) = serde_json::to_vec(&payload) else {
        return;
    };
    if let Some(parent) = cache_path.parent() {
        let _ = std::fs::create_dir_all(parent);
    }
    let tmp = cache_path.with_extension("json.tmp");
    if std::fs::write(&tmp, bytes).is_ok() {
        let _ = std::fs::rename(&tmp, cache_path);
    }
}

pub(super) fn hash_existing_images(images: &[Value]) -> HashMap<String, String> {
    hash_existing_images_cached(images, None)
}

pub(super) fn hash_existing_images_cached(
    images: &[Value],
    cache_path: Option<&Path>,
) -> HashMap<String, String> {
    let candidates = images
        .iter()
        .enumerate()
        .filter_map(|(index, image)| {
            let path_str = image["path"].as_str()?;
            Some((
                index,
                image["imageId"].as_str()?.to_owned(),
                path_str.to_owned(),
                PathBuf::from(path_str),
            ))
        })
        .collect::<Vec<_>>();
    if candidates.is_empty() {
        return HashMap::new();
    }
    let mut cached = cache_path.map(load_hash_cache).unwrap_or_default();
    let mut resolved = Vec::with_capacity(candidates.len());
    let mut to_hash = Vec::new();
    let mut next_cache: HashMap<String, HashCacheEntry> = HashMap::new();

    for (index, image_id, path_str, path) in candidates {
        let Some((size, mtime_ms)) = file_stat_fingerprint(&path) else {
            continue;
        };
        if let Some(entry) = cached.get(&path_str) {
            if entry.size == size && entry.mtime_ms == mtime_ms {
                resolved.push((index, entry.sha256.clone(), image_id));
                next_cache.insert(path_str, entry.clone());
                continue;
            }
        }
        to_hash.push((index, image_id, path_str, path, size, mtime_ms));
    }
    cached.clear();

    if !to_hash.is_empty() {
        let worker_count = thread::available_parallelism()
            .map(|count| count.get())
            .unwrap_or(2)
            .clamp(1, 4)
            .min(to_hash.len());
        let chunk_size = to_hash.len().div_ceil(worker_count);
        let (sender, receiver) = mpsc::channel();
        thread::scope(|scope| {
            for chunk in to_hash.chunks(chunk_size) {
                let sender = sender.clone();
                scope.spawn(move || {
                    for (index, image_id, path_str, path, size, mtime_ms) in chunk {
                        if let Ok(hash) = sha256_file(path) {
                            let _ = sender.send((
                                *index,
                                hash,
                                image_id.clone(),
                                path_str.clone(),
                                *size,
                                *mtime_ms,
                            ));
                        }
                    }
                });
            }
        });
        drop(sender);
        for (index, hash, image_id, path_str, size, mtime_ms) in receiver {
            next_cache.insert(
                path_str,
                HashCacheEntry {
                    size,
                    mtime_ms,
                    sha256: hash.clone(),
                },
            );
            resolved.push((index, hash, image_id));
        }
    }

    if let Some(path) = cache_path {
        save_hash_cache(path, next_cache);
    }

    resolved.sort_unstable_by_key(|(index, _, _)| *index);
    let mut by_hash = HashMap::new();
    for (_, hash, image_id) in resolved {
        by_hash.entry(hash).or_insert(image_id);
    }
    by_hash
}

pub fn preview_taggerpack(
    backend: &BackendHandle,
    data_dir: &Path,
    source: &Path,
) -> Result<ImportPreview, String> {
    if !source.is_absolute() || !source.is_file() {
        return Err("exchange source must be an existing absolute file".into());
    }
    if source
        .extension()
        .and_then(|v| v.to_str())
        .map(|v| v.eq_ignore_ascii_case("taggerpack"))
        != Some(true)
    {
        return Err("taggerpack preview requires a .taggerpack source".into());
    }
    let extract = data_dir
        .join(".taggerpack-preview")
        .join(uuid::Uuid::now_v7().to_string());
    struct Cleanup(PathBuf);
    impl Drop for Cleanup {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }
    let _cleanup = Cleanup(extract.clone());
    let (manifest, sources) = read_manifest(source, &extract)?;
    let result = (|| {
        let query = json!({"sort":{"field":"importedAt","direction":"asc"},"limit":500});
        let mut cursor = Value::Null;
        let mut existing = Vec::new();
        loop {
            let page = request(
                backend,
                "images.query",
                json!({"schemaVersion":1,"query":query,"cursor":cursor}),
            )?;
            existing.extend(page["items"].as_array().cloned().unwrap_or_default());
            cursor = page["nextCursor"].clone();
            if cursor.is_null() {
                break;
            }
        }
        let existing_by_id = existing
            .iter()
            .filter_map(|image| image["imageId"].as_str().map(|id| (id, image)))
            .collect::<HashMap<_, _>>();
        let cache_path = data_dir.join("taggerpack-hash-cache.json");
        let by_hash = hash_existing_images_cached(&existing, Some(&cache_path))
            .into_iter()
            .filter_map(|(hash, id)| {
                existing_by_id
                    .get(id.as_str())
                    .map(|image| (hash, (*image).clone()))
            })
            .collect::<HashMap<_, _>>();
        let mut matched_ids = Vec::new();
        let mut seen_ids = HashSet::new();
        for id in manifest.images.iter().filter_map(|item| {
            content_sha256(item)
                .filter(|hash| valid_sha256(hash))
                .and_then(|hash| by_hash.get(hash))
                .and_then(|image| image["imageId"].as_str())
        }) {
            if seen_ids.insert(id) {
                matched_ids.push(id.to_owned());
            }
        }
        let tag_details_by_id = load_tag_details(
            &mut |method, value| request(backend, method, value),
            &matched_ids,
        )?;
        let mut hash_matches = 0;
        let mut conflicts = Vec::new();
        for item in &manifest.images {
            let Some(hash) = content_sha256(item).filter(|hash| valid_sha256(hash)) else {
                continue;
            };
            let Some(existing) = by_hash.get(hash) else {
                continue;
            };
            hash_matches += 1;
            let id = existing["imageId"]
                .as_str()
                .ok_or("existing image ID is invalid")?;
            let detail = tag_details_by_id
                .get(id)
                .cloned()
                .unwrap_or_else(|| json!({"effectiveTags":[],"manualDecisions":[]}));
            let current_tags = tag_details(&Value::Array(tag_details_from_response(&detail)));
            let imported_tags = imported_tag_details(item).map_err(|error| error.message)?;
            if !current_tags.is_empty() && !imported_tags.is_empty() {
                conflicts.push(TaggerpackConflict {
                    content_sha256: hash.to_owned(),
                    existing_image_id: id.to_owned(),
                    existing_display_name: existing["displayName"]
                        .as_str()
                        .unwrap_or(id)
                        .to_owned(),
                    imported_display_name: item["displayName"]
                        .as_str()
                        .unwrap_or("未命名图片")
                        .to_owned(),
                    current_tags,
                    imported_tags,
                });
            }
        }
        Ok(ImportPreview {
            image_count: manifest.images.len(),
            hash_matches,
            conflicts,
        })
    })();
    drop(sources);
    result
}

pub(super) fn import_item(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    item: &Value,
    source: &ImportSource,
    collection_id: Option<&str>,
    tag_mode: TagApplyMode,
    skip_stripped_attributes: bool,
) -> Result<(), ItemError> {
    let image_id = match source {
        ImportSource::Invalid => {
            return Err(ItemError::new(
                "invalid_source_path",
                FailureStage::Source,
                "the declared source path must be a string",
            ))
        }
        ImportSource::MetadataOnly => {
            let image_id = match item["imageId"].as_str() {
                None if content_sha256(item).is_some() => {
                    return Err(ItemError::new(
                        "missing_local_original",
                        FailureStage::Source,
                        "本地图库未找到对应内容哈希的原图（仅元数据分享包需先拥有原图）",
                    ));
                }
                value => value.filter(|id| valid_image_id(id)).ok_or_else(|| {
                    ItemError::new(
                        "invalid_image_id",
                        FailureStage::Source,
                        "metadata-only import requires a canonical lowercase UUIDv7",
                    )
                })?,
            };
            if let Some(collection_id) = collection_id {
                if !valid_image_id(collection_id) {
                    return Err(ItemError::new(
                        "invalid_collection_id",
                        FailureStage::Source,
                        "target collection requires a canonical lowercase UUIDv7",
                    ));
                }
                // Match images.importFiles: importing into a collection must
                // establish membership, including when no original is supplied.
                // The backend validates both IDs exist before its atomic add;
                // an existing membership is an idempotent success (added = 0).
                let result = request(
                    "collections.images.add",
                    json!({
                        "schemaVersion": 1, "collectionId": collection_id,
                        "imageIds": [image_id], "addedAt": chrono::Utc::now().timestamp_millis()
                    }),
                )
                .map_err(|message| {
                    ItemError::new("collection_add_failed", FailureStage::Source, message)
                })?;
                if result["collectionId"].as_str() != Some(collection_id)
                    || result["requestedImageCount"].as_u64() != Some(1)
                    || !matches!(result["addedImageCount"].as_u64(), Some(0 | 1))
                {
                    return Err(ItemError::new(
                        "collection_add_response_invalid",
                        FailureStage::Source,
                        "collection image addition returned an invalid result",
                    ));
                }
            }
            image_id.to_owned()
        }
        ImportSource::Original(path) => {
            if !path.is_absolute() || path.to_str().is_none_or(|path| path.contains('\0')) {
                return Err(ItemError::new(
                    "invalid_source_path",
                    FailureStage::Source,
                    "the declared source path must be an absolute file path",
                ));
            }
            let metadata = std::fs::metadata(path).map_err(|error| {
                ItemError::new(
                    match error.kind() {
                        std::io::ErrorKind::NotFound => "file_not_found",
                        std::io::ErrorKind::PermissionDenied => "permission_denied",
                        _ => "source_read_failed",
                    },
                    FailureStage::Source,
                    format!("cannot access the declared source file: {error}"),
                )
            })?;
            if !metadata.is_file() {
                return Err(ItemError::new(
                    "invalid_source_path",
                    FailureStage::Source,
                    "the declared source path is not a file",
                ));
            }
            let result = request(
                "images.importFiles",
                json!({
                    "schemaVersion": 1, "collectionId": collection_id, "paths": [path.to_string_lossy()],
                    "importedAt": chrono::Utc::now().timestamp_millis()
                }),
            ).map_err(|message| ItemError::new("import_request_failed", FailureStage::Source, message))?;
            let items = result["items"]
                .as_array()
                .filter(|items| items.len() == 1)
                .ok_or_else(|| {
                    ItemError::new(
                        "import_response_invalid",
                        FailureStage::Source,
                        "image import returned an invalid item count",
                    )
                })?;
            let imported = &items[0];
            match imported["status"].as_str() {
                Some("imported" | "reused") => imported["imageId"]
                    .as_str()
                    .filter(|id| valid_image_id(id))
                    .ok_or_else(|| {
                        ItemError::new(
                            "invalid_image_id",
                            FailureStage::Source,
                            "image import returned an invalid image ID",
                        )
                    })?
                    .to_owned(),
                Some("failed") => {
                    return Err(ItemError::new(
                        imported["code"]
                            .as_str()
                            .filter(|code| !code.is_empty())
                            .unwrap_or("image_import_failed"),
                        FailureStage::Source,
                        imported["message"]
                            .as_str()
                            .unwrap_or("the local backend could not import the source image"),
                    ))
                }
                _ => {
                    return Err(ItemError::new(
                        "import_response_invalid",
                        FailureStage::Source,
                        "image import returned an invalid status",
                    ))
                }
            }
        }
    };
    // Earlier source, membership, or metadata writes may already be committed.
    // Report the failure stage; this compatibility import is not a catalog transaction.
    apply_metadata(request, &image_id, item, tag_mode, skip_stripped_attributes)
}

pub(super) fn record_exchange_failure(
    result: &mut ExchangeResult,
    index: usize,
    item: &Value,
    source: &ImportSource,
    error: ItemError,
) {
    result.failed_count += 1;
    if result.failures.len() >= MAX_FAILURE_DETAILS {
        return;
    }
    let display_name = item["displayName"]
        .as_str()
        .filter(|name| !name.is_empty())
        .map(str::to_owned)
        .or_else(|| match source {
            ImportSource::Original(path) => path
                .file_name()
                .map(|name| name.to_string_lossy().into_owned()),
            _ => None,
        })
        .or_else(|| {
            item["imageId"]
                .as_str()
                .filter(|id| !id.is_empty())
                .map(str::to_owned)
        })
        .unwrap_or_else(|| format!("Record {}", index + 1));
    result.failures.push(ExchangeFailure {
        record_number: index + 1,
        display_name,
        code: error.code,
        stage: error.stage,
        message: error.message,
    });
}

pub fn import_data(
    backend: &BackendHandle,
    data_dir: &Path,
    source: &Path,
    collection_id: Option<&str>,
    overwrite_hashes: &HashSet<String>,
    conflict_policy: TagConflictPolicy,
) -> Result<ExchangeResult, String> {
    import_data_with_policy_mode(
        data_dir,
        source,
        collection_id,
        overwrite_hashes,
        conflict_policy,
        |method, value| request(backend, method, value),
    )
}

#[cfg(test)]
pub(super) fn import_data_with_request(
    data_dir: &Path,
    source: &Path,
    collection_id: Option<&str>,
    request: impl FnMut(&str, Value) -> Result<Value, String>,
) -> Result<ExchangeResult, String> {
    import_data_with_policy_mode(
        data_dir,
        source,
        collection_id,
        &HashSet::new(),
        TagConflictPolicy::Skip,
        request,
    )
}

#[cfg(test)]
pub(super) fn import_data_with_policy(
    data_dir: &Path,
    source: &Path,
    collection_id: Option<&str>,
    overwrite_hashes: &HashSet<String>,
    request: impl FnMut(&str, Value) -> Result<Value, String>,
) -> Result<ExchangeResult, String> {
    import_data_with_policy_mode(
        data_dir,
        source,
        collection_id,
        overwrite_hashes,
        TagConflictPolicy::Skip,
        request,
    )
}

pub(super) fn import_data_with_policy_mode(
    data_dir: &Path,
    source: &Path,
    collection_id: Option<&str>,
    overwrite_hashes: &HashSet<String>,
    conflict_policy: TagConflictPolicy,
    mut request: impl FnMut(&str, Value) -> Result<Value, String>,
) -> Result<ExchangeResult, String> {
    if !source.is_absolute() || !source.is_file() {
        return Err("exchange source must be an existing absolute file".into());
    }
    let extension = source
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase();
    let (manifest, sources) = if extension == "taggerpack" {
        let (manifest, paths) = read_manifest(
            source,
            &data_dir
                .join("imported-assets")
                .join(uuid::Uuid::now_v7().to_string()),
        )?;
        let sources = paths
            .into_iter()
            .map(|path| {
                if path.as_os_str().is_empty() {
                    ImportSource::MetadataOnly
                } else {
                    ImportSource::Original(path)
                }
            })
            .collect::<Vec<_>>();
        (manifest, sources)
    } else if extension == "json" {
        let file =
            File::open(source).map_err(|error| format!("failed to open JSON import: {error}"))?;
        let manifest: Manifest = serde_json::from_reader(file)
            .map_err(|error| format!("invalid JSON import: {error}"))?;
        let sources = manifest
            .images
            .iter()
            .map(|item| ImportSource::from_value(item.get("path")))
            .collect();
        (manifest, sources)
    } else if extension == "csv" {
        let mut reader = csv::Reader::from_path(source)
            .map_err(|error| format!("failed to open CSV import: {error}"))?;
        let headers = reader
            .headers()
            .map_err(|error| format!("invalid CSV header: {error}"))?
            .clone();
        let mut images = Vec::new();
        let mut sources = Vec::new();
        for record in reader.records() {
            let record = record.map_err(|error| format!("invalid CSV row: {error}"))?;
            let get = |name: &str| {
                headers
                    .iter()
                    .position(|header| header == name)
                    .and_then(|index| record.get(index))
                    .unwrap_or_default()
            };
            sources.push(if get("sourcePath").is_empty() {
                ImportSource::MetadataOnly
            } else {
                ImportSource::Original(PathBuf::from(get("sourcePath")))
            });
            images.push(json!({
                "imageId": get("imageId"), "displayName": get("displayName"), "favorite": get("favorite") == "true",
                "rating": get("rating").parse::<i64>().ok(), "note": get("note"),
                "tags": if get("tags").is_empty() { json!([]) } else {
                    serde_json::from_str::<Value>(get("tags")).unwrap_or(Value::Null)
                }
            }));
        }
        (
            Manifest {
                format: FORMAT.into(),
                version: VERSION,
                exported_at: 0,
                privacy: None,
                images,
            },
            sources,
        )
    } else {
        return Err("unsupported image exchange source".into());
    };
    let valid_version = if extension == "taggerpack" {
        manifest.version == PACK_VERSION_V2 || manifest.version == PACK_VERSION
    } else {
        manifest.version == VERSION
    };
    if manifest.format != FORMAT || !valid_version || manifest.images.len() != sources.len() {
        return Err("image exchange manifest version is unsupported".into());
    }
    if manifest.images.len() > MAX_IMAGES {
        return Err("image exchange item limit exceeded".into());
    }
    let mut existing_images = Vec::new();
    if extension == "taggerpack"
        && manifest.images.iter().any(|item| {
            content_sha256(item)
                .filter(|hash| valid_sha256(hash))
                .is_some()
        })
    {
        let mut cursor = Value::Null;
        loop {
            let page = request(
                "images.query",
                json!({"schemaVersion":1,"query":{"sort":{"field":"importedAt","direction":"asc"},"limit":500},"cursor":cursor}),
            )?;
            existing_images.extend(page["items"].as_array().cloned().unwrap_or_default());
            cursor = page["nextCursor"].clone();
            if cursor.is_null() {
                break;
            }
        }
    }
    let cache_path = data_dir.join("taggerpack-hash-cache.json");
    let existing_by_hash = hash_existing_images_cached(&existing_images, Some(&cache_path));
    let mut matched_ids = Vec::new();
    let mut seen_ids = HashSet::new();
    for id in manifest.images.iter().filter_map(|item| {
        content_sha256(item)
            .filter(|hash| valid_sha256(hash))
            .and_then(|hash| existing_by_hash.get(hash).map(String::as_str))
    }) {
        if seen_ids.insert(id) {
            matched_ids.push(id.to_owned());
        }
    }
    let (tag_details_by_id, tag_details_error) = if extension == "taggerpack" {
        match load_tag_details(&mut request, &matched_ids) {
            Ok(details) => (details, None),
            Err(message) => (HashMap::new(), Some(message)),
        }
    } else {
        (HashMap::new(), None)
    };
    let mut result = ExchangeResult {
        image_count: manifest.images.len(),
        imported_count: 0,
        failed_count: 0,
        filtered_count: 0,
        failures: Vec::new(),
    };
    let skip_stripped_attributes = manifest
        .privacy
        .as_ref()
        .and_then(|privacy| privacy["stripPrivateMetadata"].as_bool())
        == Some(true);
    for (index, (original_item, source)) in manifest.images.iter().zip(sources).enumerate() {
        let mut item = original_item.clone();
        let mut effective_source = source.clone();
        let mut tag_mode = TagApplyMode::Import;
        if extension == "taggerpack" {
            if let Some(hash) = content_sha256(&item)
                .filter(|hash| valid_sha256(hash))
                .map(str::to_owned)
            {
                if let Some(existing_id) = existing_by_hash.get(&hash).cloned() {
                    item["imageId"] = Value::from(existing_id.clone());
                    effective_source = ImportSource::MetadataOnly;
                    if let Some(message) = tag_details_error.as_ref() {
                        record_exchange_failure(
                            &mut result,
                            index,
                            &item,
                            &source,
                            ItemError::new(
                                "tag_mapping_failed",
                                FailureStage::Tags,
                                message.clone(),
                            ),
                        );
                        continue;
                    }
                    let current = tag_details_by_id
                        .get(&existing_id)
                        .cloned()
                        .unwrap_or_else(|| json!({"effectiveTags":[],"manualDecisions":[]}));
                    let imported = match imported_tag_details(&item) {
                        Ok(value) => value,
                        Err(error) => {
                            record_exchange_failure(&mut result, index, &item, &source, error);
                            continue;
                        }
                    };
                    let current_tags =
                        tag_details(&Value::Array(tag_details_from_response(&current)));
                    if current_tags.is_empty() {
                        tag_mode = TagApplyMode::Import;
                    } else if imported.is_empty() {
                        tag_mode = TagApplyMode::Keep;
                    } else if overwrite_hashes.contains(&hash)
                        || conflict_policy == TagConflictPolicy::Overwrite
                    {
                        tag_mode = TagApplyMode::Overwrite(current);
                    } else if conflict_policy == TagConflictPolicy::Merge {
                        tag_mode = TagApplyMode::Import;
                    } else {
                        tag_mode = TagApplyMode::Keep;
                    }
                } else if matches!(source, ImportSource::MetadataOnly) {
                    // A metadata-only record with a content identity must not
                    // fall back to a foreign catalog ID when no original matches.
                    item["imageId"] = Value::Null;
                }
            }
        }
        match import_item(
            &mut request,
            &item,
            &effective_source,
            collection_id,
            tag_mode,
            skip_stripped_attributes,
        ) {
            Ok(()) => result.imported_count += 1,
            Err(error) => {
                record_exchange_failure(&mut result, index, &item, &source, error);
            }
        }
    }
    Ok(result)
}
