use super::{
    ExchangeFailure, ExchangeResult, ExportPrivacyOptions, FailureStage, Manifest, FORMAT,
    MAX_ARCHIVE_BYTES, MAX_FAILURE_DETAILS, MAX_IMAGES, MAX_MANIFEST_BYTES, PACK_VERSION,
    PACK_VERSION_V2,
};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::{
    collections::{HashMap, HashSet},
    fs::File,
    io::{Read, Seek, SeekFrom, Write},
    path::{Component, Path, PathBuf},
};
use zip::{write::SimpleFileOptions, CompressionMethod, ZipArchive, ZipWriter};

pub(super) fn safe_archive_path(value: &str) -> Option<PathBuf> {
    if value.is_empty() || value.starts_with(['/', '\\']) {
        return None;
    }
    let normalized = value.replace('\\', "/");
    if normalized
        .split('/')
        .any(|part| part.is_empty() || part == "." || part == ".." || part.contains(':'))
    {
        return None;
    }
    let path = PathBuf::from(normalized);
    if path.is_absolute()
        || path
            .components()
            .any(|part| !matches!(part, Component::Normal(_)))
    {
        return None;
    }
    Some(path)
}

// Hash exactly the bytes copied, with bounded memory and an actual byte limit.
// Header recognition is an early type check; the backend still owns image decoding.
pub(super) fn copy_original(
    input: &mut impl Read,
    output: &mut impl Write,
    limit: u64,
) -> Result<(u64, String), String> {
    let mut hasher = Sha256::new();
    let mut buffer = vec![0_u8; 64 * 1024];
    let mut header = Vec::with_capacity(32);
    let mut size = 0_u64;
    let mut input = input.take(limit.saturating_add(1));
    loop {
        let count = input
            .read(&mut buffer)
            .map_err(|error| format!("failed to read taggerpack original: {error}"))?;
        if count == 0 {
            break;
        }
        size += count as u64;
        if size > limit {
            return Err("taggerpack original exceeds its size limit".into());
        }
        header.extend_from_slice(&buffer[..count.min(32 - header.len())]);
        hasher.update(&buffer[..count]);
        output
            .write_all(&buffer[..count])
            .map_err(|error| format!("failed to write taggerpack original: {error}"))?;
    }
    if !matches!(
        image::guess_format(&header),
        Ok(image::ImageFormat::Png
            | image::ImageFormat::Jpeg
            | image::ImageFormat::Gif
            | image::ImageFormat::WebP
            | image::ImageFormat::Bmp
            | image::ImageFormat::Tiff)
    ) {
        return Err("taggerpack original has an unsupported image type".into());
    }
    Ok((size, format!("{:x}", hasher.finalize())))
}

pub(super) fn sha256_file(path: &Path) -> Result<String, String> {
    let mut file =
        File::open(path).map_err(|error| format!("failed to read image for hash: {error}"))?;
    let mut hasher = Sha256::new();
    let mut buffer = vec![0_u8; 64 * 1024];
    loop {
        let count = file
            .read(&mut buffer)
            .map_err(|error| format!("failed to hash image: {error}"))?;
        if count == 0 {
            break;
        }
        hasher.update(&buffer[..count]);
    }
    Ok(format!("{:x}", hasher.finalize()))
}

pub(super) fn valid_sha256(value: &str) -> bool {
    value.len() == 64
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

pub(super) fn content_sha256(item: &Value) -> Option<&str> {
    item["contentSha256"]
        .as_str()
        .or_else(|| item["archiveSha256"].as_str())
}

/// Hash existing catalog assets concurrently. A taggerpack preview/import can
/// otherwise spend most of its time reading every image serially before the
/// first metadata RPC is issued. Four workers keep the disk queue bounded on
/// desktop systems while still overlapping independent files.

#[cfg(test)]
pub(super) fn write_taggerpack(
    destination: &Path,
    images: Vec<Value>,
    exported_at: i64,
    include_originals: bool,
    resolve: impl FnMut(&str) -> Result<PathBuf, String>,
) -> Result<ExchangeResult, String> {
    write_taggerpack_with_privacy(
        destination,
        images,
        exported_at,
        include_originals,
        &ExportPrivacyOptions::default(),
        0,
        resolve,
    )
}

pub(super) fn write_taggerpack_with_privacy(
    destination: &Path,
    images: Vec<Value>,
    exported_at: i64,
    include_originals: bool,
    privacy: &ExportPrivacyOptions,
    filtered_count: usize,
    mut resolve: impl FnMut(&str) -> Result<PathBuf, String>,
) -> Result<ExchangeResult, String> {
    if images.len() > MAX_IMAGES {
        return Err("taggerpack image limit exceeded".into());
    }
    let parent = destination
        .parent()
        .ok_or("taggerpack destination has no parent")?;
    let mut staged = tempfile::NamedTempFile::new_in(parent)
        .map_err(|error| format!("failed to stage taggerpack export: {error}"))?;
    let mut archive = ZipWriter::new(staged.as_file_mut());
    let options = SimpleFileOptions::default()
        .compression_method(CompressionMethod::Deflated)
        .unix_permissions(0o600);
    let mut remaining = MAX_ARCHIVE_BYTES;
    let mut seen_ids = HashSet::new();
    let mut seen_hashes = HashSet::new();
    let mut output_images = Vec::with_capacity(images.len());
    let mut failures = Vec::new();
    let mut failed_count = 0;

    for (index, image) in images.into_iter().enumerate() {
        let id = image["imageId"]
            .as_str()
            .ok_or("taggerpack image ID is missing")?
            .to_owned();
        let uuid = uuid::Uuid::parse_str(&id).map_err(|_| "taggerpack image ID is invalid")?;
        if !seen_ids.insert(uuid) {
            return Err("taggerpack contains duplicate image IDs".into());
        }

        let mut entry = serde_json::Map::new();
        if let Some(name) = image.get("displayName").and_then(Value::as_str) {
            entry.insert("displayName".into(), Value::from(name));
        }
        for key in [
            "width",
            "height",
            "mimeType",
            "tags",
            "tagDetails",
            "embedding",
        ] {
            if let Some(value) = image.get(key) {
                if !value.is_null() {
                    entry.insert(key.into(), value.clone());
                }
            }
        }
        if let Some(collections) = image.get("collections").and_then(Value::as_array) {
            let names: Vec<Value> = collections
                .iter()
                .filter_map(|item| {
                    item.as_str()
                        .or_else(|| item.get("name").and_then(Value::as_str))
                        .filter(|name| !name.is_empty())
                        .map(Value::from)
                })
                .collect();
            if !names.is_empty() {
                entry.insert("collections".into(), Value::Array(names));
            }
        }
        if !privacy.strip_private_metadata {
            for key in ["favorite", "rating", "note"] {
                if let Some(value) = image.get(key) {
                    if !value.is_null() {
                        entry.insert(key.into(), value.clone());
                    }
                }
            }
        }

        if include_originals {
            let source = resolve(&id)?;
            let content_sha256 = sha256_file(&source)?;
            if !seen_hashes.insert(content_sha256.clone()) {
                // Content-addressed v3 deduplicates identical files inside one share pack.
                continue;
            }
            let extension = source
                .extension()
                .and_then(|value| value.to_str())
                .filter(|value| {
                    !value.is_empty()
                        && value.len() <= 10
                        && value.bytes().all(|c| c.is_ascii_alphanumeric())
                })
                .unwrap_or("bin")
                .to_ascii_lowercase();
            let archive_path = format!("originals/{content_sha256}.{extension}");
            archive
                .start_file(&archive_path, options)
                .map_err(|error| format!("failed to add taggerpack entry: {error}"))?;
            let mut input = File::open(&source)
                .map_err(|error| format!("failed to read original for taggerpack: {error}"))?;
            let (size, sha256) = copy_original(&mut input, &mut archive, remaining)?;
            if sha256 != content_sha256 {
                return Err("taggerpack original changed while reading".into());
            }
            remaining -= size;
            entry.insert("contentSha256".into(), Value::from(sha256.clone()));
            entry.insert("archivePath".into(), Value::from(archive_path));
            entry.insert("archiveSize".into(), Value::from(size));
            entry.insert("archiveSha256".into(), Value::from(sha256));
        } else {
            let hash = image["path"]
                .as_str()
                .filter(|path| !path.is_empty())
                .ok_or_else(|| "source path is missing".to_owned())
                .and_then(|path| sha256_file(Path::new(path)));
            let content_sha256 = match hash {
                Ok(hash) => hash,
                Err(message) => {
                    // V3 needs a real content hash to match the original on import.
                    // Omit only this record rather than aborting the entire export.
                    failed_count += 1;
                    if failures.len() < MAX_FAILURE_DETAILS {
                        failures.push(ExchangeFailure {
                            record_number: index + 1,
                            display_name: image["displayName"].as_str().unwrap_or(&id).to_owned(),
                            code: "original_unreadable".into(),
                            stage: FailureStage::Source,
                            message,
                        });
                    }
                    continue;
                }
            };
            if !seen_hashes.insert(content_sha256.clone()) {
                continue;
            }
            entry.insert("contentSha256".into(), Value::from(content_sha256));
        }
        output_images.push(Value::Object(entry));
    }

    let image_count = output_images.len();
    if image_count == 0 && failed_count > 0 {
        let first = &failures[0];
        return Err(format!(
            "No originals could be read ({failed_count} skipped). Restore or relink the originals and retry. First failure: {}: {}",
            first.display_name, first.message,
        ));
    }
    let manifest = Manifest {
        format: FORMAT.into(),
        version: PACK_VERSION,
        exported_at,
        privacy: Some(json!({
            "stripPrivateMetadata": privacy.strip_private_metadata,
            "allowedRatings": privacy.allowed_ratings,
            "filteredCount": filtered_count,
        })),
        images: output_images,
    };
    let bytes = serde_json::to_vec_pretty(&manifest)
        .map_err(|error| format!("failed to encode taggerpack manifest: {error}"))?;
    if bytes.len() as u64 > MAX_MANIFEST_BYTES || bytes.len() as u64 > remaining {
        return Err("taggerpack manifest exceeds its size limit".into());
    }
    archive
        .start_file("manifest.json", options)
        .map_err(|error| format!("failed to add taggerpack manifest: {error}"))?;
    archive
        .write_all(&bytes)
        .map_err(|error| format!("failed to write taggerpack manifest: {error}"))?;
    archive
        .finish()
        .map_err(|error| format!("failed to finish taggerpack: {error}"))?;
    staged
        .as_file()
        .sync_all()
        .map_err(|error| format!("failed to flush taggerpack: {error}"))?;
    staged
        .persist(destination)
        .map_err(|error| format!("failed to publish taggerpack: {error}"))?;
    Ok(ExchangeResult {
        image_count,
        imported_count: 0,
        failed_count,
        filtered_count,
        failures,
    })
}

pub(super) fn validate_zip_directory(
    reader: &mut File,
    start: u64,
    offsets: &[u64],
) -> Result<(), String> {
    // zip 4 keeps an IndexMap of filenames and silently replaces exact duplicates.
    // Compare its surviving entries with the raw directory layout so hidden
    // records cannot bypass entry/type/size checks. Only read fixed headers;
    // ZIP64 and other variable fields remain the ZIP library's responsibility.
    let invalid = "taggerpack has a duplicate or inconsistent ZIP directory";
    let mut position = start;
    for &offset in offsets {
        if position != offset {
            return Err(invalid.into());
        }
        reader
            .seek(SeekFrom::Start(position))
            .map_err(|_| invalid)?;
        let mut header = [0_u8; 46];
        reader.read_exact(&mut header).map_err(|_| invalid)?;
        if &header[..4] != b"PK\x01\x02" {
            return Err(invalid.into());
        }
        let length = |index| u16::from_le_bytes([header[index], header[index + 1]]) as u64;
        position = position
            .checked_add(46 + length(28) + length(30) + length(32))
            .ok_or(invalid)?;
    }
    reader
        .seek(SeekFrom::Start(position))
        .map_err(|_| invalid)?;
    let mut signature = [0_u8; 4];
    reader.read_exact(&mut signature).map_err(|_| invalid)?;
    if &signature == b"PK\x01\x02" {
        return Err(invalid.into());
    }
    Ok(())
}

pub(super) fn read_manifest(
    source: &Path,
    extract_root: &Path,
) -> Result<(Manifest, Vec<PathBuf>), String> {
    let file = File::open(source).map_err(|error| format!("failed to open taggerpack: {error}"))?;
    let mut directory_reader = file
        .try_clone()
        .map_err(|error| format!("failed to inspect taggerpack directory: {error}"))?;
    let mut archive =
        ZipArchive::new(file).map_err(|error| format!("invalid taggerpack: {error}"))?;
    if archive.len() > MAX_IMAGES + 1 {
        return Err("taggerpack entry limit exceeded".into());
    }
    let mut total = 0_u64;
    let mut entries = HashMap::new();
    let mut portable_names = HashSet::new();
    let mut directory_offsets = Vec::with_capacity(archive.len());
    for index in 0..archive.len() {
        let entry = archive
            .by_index(index)
            .map_err(|error| format!("invalid taggerpack entry: {error}"))?;
        directory_offsets.push(entry.central_header_start());
        total = total
            .checked_add(entry.size())
            .ok_or("taggerpack size overflow")?;
        let kind = entry.unix_mode().unwrap_or(0) & 0o170000;
        // v2 uses only regular files and canonical forward-slash names. Reject
        // aliases on Windows too, so one archive has the same meaning everywhere.
        if total > MAX_ARCHIVE_BYTES
            || safe_archive_path(entry.name()).is_none()
            || entry.name().contains('\\')
            || entry.is_dir()
            || (kind != 0 && kind != 0o100000)
            || !portable_names.insert(entry.name().to_ascii_lowercase())
        {
            return Err("taggerpack contains an unsafe entry".into());
        }
        entries.insert(entry.name().to_owned(), entry.size());
    }
    validate_zip_directory(
        &mut directory_reader,
        archive.central_directory_start(),
        &directory_offsets,
    )?;
    let manifest: Manifest = {
        let mut entry = archive
            .by_name("manifest.json")
            .map_err(|_| "taggerpack manifest is missing".to_string())?;
        if entry.size() > MAX_MANIFEST_BYTES {
            return Err("taggerpack manifest is too large".into());
        }
        let mut bytes = Vec::new();
        (&mut entry)
            .take(MAX_MANIFEST_BYTES + 1)
            .read_to_end(&mut bytes)
            .map_err(|error| format!("failed to read taggerpack manifest: {error}"))?;
        if bytes.len() as u64 > MAX_MANIFEST_BYTES || bytes.len() as u64 != entry.size() {
            return Err("taggerpack manifest size is invalid".into());
        }
        serde_json::from_slice(&bytes)
            .map_err(|error| format!("invalid taggerpack manifest: {error}"))?
    };
    // Validate every declaration before creating files or making backend requests.
    if manifest.format != FORMAT
        || (manifest.version != PACK_VERSION_V2 && manifest.version != PACK_VERSION)
    {
        return Err(
            "taggerpack manifest version is unsupported; re-export as version 2 or 3".into(),
        );
    }
    if manifest.images.len() > MAX_IMAGES {
        return Err("taggerpack image limit exceeded".into());
    }
    entries.remove("manifest.json");
    let mut ids = HashSet::new();
    let mut hashes = HashSet::new();
    let is_v3 = manifest.version == PACK_VERSION;
    for image in &manifest.images {
        let canonical_stem = if is_v3 {
            let digest = image["contentSha256"]
                .as_str()
                .ok_or("taggerpack content checksum is missing")?;
            if !valid_sha256(digest) {
                return Err("taggerpack content checksum is invalid".into());
            }
            if !hashes.insert(digest.to_owned()) {
                return Err("taggerpack contains duplicate content hashes".into());
            }
            digest.to_owned()
        } else {
            let id = image["imageId"]
                .as_str()
                .ok_or("taggerpack image ID is missing")?;
            let uuid = uuid::Uuid::parse_str(id).map_err(|_| "taggerpack image ID is invalid")?;
            if !ids.insert(uuid) {
                return Err("taggerpack contains duplicate image IDs".into());
            }
            if let Some(content) = image.get("contentSha256") {
                let digest = content
                    .as_str()
                    .ok_or("taggerpack content checksum is invalid")?;
                if !valid_sha256(digest) {
                    return Err("taggerpack content checksum is invalid".into());
                }
            }
            uuid.to_string()
        };
        let Some(name_value) = image.get("archivePath") else {
            if image.get("archiveSize").is_some() || image.get("archiveSha256").is_some() {
                return Err("taggerpack original declaration is incomplete".into());
            }
            continue;
        };
        let name = name_value
            .as_str()
            .ok_or("taggerpack original path is invalid")?;
        let relative = safe_archive_path(name).ok_or("taggerpack original path is unsafe")?;
        let extension = relative
            .extension()
            .and_then(|value| value.to_str())
            .unwrap_or_default();
        if name != format!("originals/{canonical_stem}.{extension}")
            || extension.is_empty()
            || extension.len() > 10
            || !extension.bytes().all(|c| c.is_ascii_alphanumeric())
        {
            return Err("taggerpack original path is not canonical".into());
        }
        let size = image["archiveSize"]
            .as_u64()
            .ok_or("taggerpack original size is missing or invalid")?;
        let digest = image["archiveSha256"]
            .as_str()
            .ok_or("taggerpack original checksum is missing")?;
        if !valid_sha256(digest) {
            return Err("taggerpack original checksum is invalid".into());
        }
        if is_v3 && digest != canonical_stem {
            return Err("taggerpack original checksum or size mismatch".into());
        }
        if entries.remove(name) != Some(size) {
            return Err("taggerpack original is missing, repeated, or has an invalid size".into());
        }
    }
    if !entries.is_empty() {
        return Err("taggerpack contains undeclared originals".into());
    }
    if extract_root
        .try_exists()
        .map_err(|error| format!("failed to inspect import destination: {error}"))?
    {
        return Err("taggerpack import destination already exists".into());
    }
    let mut sources = Vec::with_capacity(manifest.images.len());
    if manifest
        .images
        .iter()
        .all(|image| image.get("archivePath").is_none())
    {
        sources.resize(manifest.images.len(), PathBuf::new());
        return Ok((manifest, sources));
    }
    let parent = extract_root
        .parent()
        .ok_or("taggerpack import destination has no parent")?;
    std::fs::create_dir_all(parent)
        .map_err(|error| format!("failed to create taggerpack import parent: {error}"))?;
    let staging = tempfile::Builder::new()
        .prefix(".taggerpack-")
        .tempdir_in(parent)
        .map_err(|error| format!("failed to stage taggerpack import: {error}"))?;
    for image in &manifest.images {
        let Some(name) = image["archivePath"].as_str() else {
            sources.push(PathBuf::new());
            continue;
        };
        let filename = Path::new(name)
            .file_name()
            .ok_or("taggerpack original name is invalid")?;
        let mut entry = archive
            .by_name(name)
            .map_err(|_| "taggerpack original is missing".to_string())?;
        let mut output = File::options()
            .write(true)
            .create_new(true)
            .open(staging.path().join(filename))
            .map_err(|error| format!("failed to create imported original: {error}"))?;
        let (size, sha256) = copy_original(&mut entry, &mut output, entry_size(image))?;
        if size != entry_size(image) || image["archiveSha256"].as_str() != Some(sha256.as_str()) {
            return Err("taggerpack original checksum or size mismatch".into());
        }
        if let Some(content_sha256) = image["contentSha256"].as_str() {
            if content_sha256 != sha256 {
                return Err("taggerpack content checksum or original checksum mismatch".into());
            }
        }
        output
            .sync_all()
            .map_err(|error| format!("failed to flush imported original: {error}"))?;
        sources.push(extract_root.join(filename));
    }
    // Same-filesystem rename publishes only a fully verified set of originals.
    // TempDir removes staging automatically on every validation/IO error.
    std::fs::rename(staging.path(), extract_root)
        .map_err(|error| format!("failed to publish imported originals: {error}"))?;
    Ok((manifest, sources))
}

pub(super) fn entry_size(image: &Value) -> u64 {
    image["archiveSize"]
        .as_u64()
        .expect("original size was validated before extraction")
}

pub(super) fn valid_image_id(value: &str) -> bool {
    uuid::Uuid::parse_str(value).is_ok_and(|id| {
        id.get_version_num() == 7
            && id.get_variant() == uuid::Variant::RFC4122
            && id.hyphenated().to_string() == value
    })
}
