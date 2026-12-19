mod archive;
mod import;
mod tags;

pub use import::{import_data, preview_taggerpack};

use crate::BackendHandle;
#[cfg(test)]
use archive::{copy_original, read_manifest, safe_archive_path, write_taggerpack};
#[cfg(test)]
use import::{hash_existing_images, import_data_with_policy, import_data_with_request};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
#[cfg(test)]
use sha2::{Digest, Sha256};
#[cfg(test)]
use std::{collections::HashSet, io::Write};
use std::{
    fs::File,
    path::{Path, PathBuf},
};
use tags::tag_details_from_response;
#[cfg(test)]
use zip::{write::SimpleFileOptions, CompressionMethod, ZipWriter};

pub(super) const FORMAT: &str = "alice-image-exchange";
pub(super) const VERSION: u64 = 1;
pub(super) const PACK_VERSION_V2: u64 = 2;
pub(super) const PACK_VERSION: u64 = 3;
pub(super) const MAX_IMAGES: usize = 100_000;
pub(super) const MAX_MANIFEST_BYTES: u64 = 64 * 1024 * 1024;
pub(super) const MAX_ARCHIVE_BYTES: u64 = 50 * 1024 * 1024 * 1024;
pub(super) const MAX_FAILURE_DETAILS: usize = 100;

#[derive(Clone, Debug, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExportPrivacyOptions {
    #[serde(default)]
    pub strip_private_metadata: bool,
    #[serde(default)]
    pub allowed_ratings: Option<Vec<String>>,
}

#[derive(Clone, Copy, Debug, Default, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub enum TagConflictPolicy {
    #[default]
    Skip,
    Merge,
    Overwrite,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExchangeResult {
    pub(super) image_count: usize,
    pub(super) imported_count: usize,
    pub(super) failed_count: usize,
    #[serde(default)]
    pub(super) filtered_count: usize,
    pub(super) failures: Vec<ExchangeFailure>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TagExchangeDetail {
    pub name: String,
    pub category: i32,
    pub confidence: Option<f64>,
    pub source: String,
    pub state: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TaggerpackConflict {
    pub content_sha256: String,
    pub existing_image_id: String,
    pub existing_display_name: String,
    pub imported_display_name: String,
    pub current_tags: Vec<TagExchangeDetail>,
    pub imported_tags: Vec<TagExchangeDetail>,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ImportPreview {
    pub image_count: usize,
    pub hash_matches: usize,
    pub conflicts: Vec<TaggerpackConflict>,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExchangeFailure {
    pub(super) record_number: usize,
    pub(super) display_name: String,
    pub(super) code: String,
    pub(super) stage: FailureStage,
    pub(super) message: String,
}

#[derive(Debug, Serialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub(super) enum FailureStage {
    Source,
    Attributes,
    Tags,
}

pub(super) struct ItemError {
    code: String,
    stage: FailureStage,
    message: String,
}

impl ItemError {
    pub(super) fn new(code: &str, stage: FailureStage, message: impl Into<String>) -> Self {
        Self {
            code: code.into(),
            stage,
            message: message.into(),
        }
    }
}

#[derive(Clone)]
pub(super) enum ImportSource {
    MetadataOnly,
    Original(PathBuf),
    Invalid,
}

impl ImportSource {
    fn from_value(value: Option<&Value>) -> Self {
        match value {
            None => Self::MetadataOnly,
            Some(Value::String(path)) if path.is_empty() => Self::MetadataOnly,
            Some(Value::String(path)) => Self::Original(PathBuf::from(path)),
            Some(_) => Self::Invalid,
        }
    }
}

#[derive(Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub(super) struct Manifest {
    pub(super) format: String,
    pub(super) version: u64,
    pub(super) exported_at: i64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(super) privacy: Option<Value>,
    pub(super) images: Vec<Value>,
}

pub(super) fn request(
    backend: &BackendHandle,
    method: &str,
    value: Value,
) -> Result<Value, String> {
    let Value::Object(params) = value else {
        return Err("exchange request must be an object".into());
    };
    backend.request(method, params)
}

pub(super) fn collect_images(
    backend: &BackendHandle,
    collection_id: Option<&str>,
) -> Result<Vec<Value>, String> {
    let mut cursor = Value::Null;
    let mut images = Vec::new();
    loop {
        let mut query = json!({
            "sort": {"field": "importedAt", "direction": "asc"},
            "limit": 500
        });
        if let Some(collection_id) = collection_id {
            query["collectionId"] = Value::from(collection_id);
        }
        let result = request(
            backend,
            "images.query",
            json!({"schemaVersion": 1, "query": query, "cursor": cursor}),
        )?;
        let page = result["items"]
            .as_array()
            .ok_or("image exchange query returned invalid items")?;
        images.extend(page.iter().cloned());
        cursor = result["nextCursor"].clone();
        if cursor.is_null() {
            break;
        }
        if images.len() > 1_000_000 {
            return Err("image exchange item limit exceeded".into());
        }
    }

    for chunk in images.chunks_mut(100) {
        let ids = chunk
            .iter()
            .filter_map(|item| item["imageId"].as_str())
            .collect::<Vec<_>>();
        let details = request(
            backend,
            "images.tags.batchGet",
            json!({"schemaVersion": 1, "imageIds": ids}),
        )?;
        for (image, detail) in chunk.iter_mut().zip(
            details["items"]
                .as_array()
                .ok_or("image exchange tag response is invalid")?,
        ) {
            let effective = detail["effectiveTags"]
                .as_array()
                .cloned()
                .unwrap_or_default();
            image["tags"] = Value::Array(
                effective
                    .iter()
                    .filter_map(|tag| tag["name"].as_str().map(Value::from))
                    .collect(),
            );
            image["tagDetails"] = Value::Array(tag_details_from_response(&detail));
            if let Some(collections) = detail["collections"].as_array() {
                image["collections"] = Value::Array(
                    collections
                        .iter()
                        .filter_map(|collection| {
                            let id = collection["id"].as_str()?;
                            let name = collection["name"].as_str().unwrap_or_default();
                            Some(json!({"id": id, "name": name}))
                        })
                        .collect(),
                );
            }
        }
    }
    Ok(images)
}

pub(super) fn filter_images_by_ratings(
    images: Vec<Value>,
    allowed_ratings: Option<&[String]>,
) -> (Vec<Value>, usize) {
    let Some(allowed) = allowed_ratings.filter(|list| !list.is_empty()) else {
        return (images, 0);
    };
    let allowed_set: std::collections::HashSet<String> = allowed
        .iter()
        .map(|item| item.trim().to_ascii_lowercase())
        .filter(|item| !item.is_empty())
        .collect();
    if allowed_set.is_empty() {
        return (images, 0);
    }
    let total = images.len();
    let kept = images
        .into_iter()
        .filter(|image| {
            let ratings: Vec<String> = image["tagDetails"]
                .as_array()
                .into_iter()
                .flatten()
                .filter(|tag| tag["category"].as_i64() == Some(9))
                .filter(|tag| tag["state"].as_str() != Some("rejected"))
                .filter_map(|tag| tag["name"].as_str().map(|name| name.to_ascii_lowercase()))
                .collect();
            !ratings.is_empty() && ratings.iter().all(|rating| allowed_set.contains(rating))
        })
        .collect::<Vec<_>>();
    let filtered_count = total.saturating_sub(kept.len());
    (kept, filtered_count)
}

pub fn export_data(
    backend: &BackendHandle,
    destination: &Path,
    format: &str,
    collection_id: Option<&str>,
    include_originals: bool,
    privacy: ExportPrivacyOptions,
) -> Result<ExchangeResult, String> {
    if !destination.is_absolute() {
        return Err("exchange destination must be absolute".into());
    }
    let raw_images = collect_images(backend, collection_id)?;
    let (images, filtered_count) = if format == "taggerpack" {
        filter_images_by_ratings(raw_images, privacy.allowed_ratings.as_deref())
    } else {
        (raw_images, 0)
    };
    let image_count = images.len();
    let exported_at = chrono::Utc::now().timestamp_millis();
    match format {
        "json" => {
            let manifest = Manifest {
                format: FORMAT.into(),
                version: VERSION,
                exported_at,
                privacy: None,
                images,
            };
            let file = File::create(destination)
                .map_err(|error| format!("failed to create JSON export: {error}"))?;
            serde_json::to_writer_pretty(file, &manifest)
                .map_err(|error| format!("failed to write JSON export: {error}"))?;
        }
        "csv" => {
            let mut writer = csv::Writer::from_path(destination)
                .map_err(|error| format!("failed to create CSV export: {error}"))?;
            writer
                .write_record([
                    "imageId",
                    "sourcePath",
                    "displayName",
                    "favorite",
                    "rating",
                    "note",
                    "tags",
                    "width",
                    "height",
                    "averageRgb",
                ])
                .map_err(|error| format!("failed to write CSV header: {error}"))?;
            for image in &images {
                writer
                    .write_record([
                        image["imageId"].as_str().unwrap_or_default().to_string(),
                        image["path"].as_str().unwrap_or_default().to_string(),
                        image["displayName"]
                            .as_str()
                            .unwrap_or_default()
                            .to_string(),
                        image["favorite"].as_bool().unwrap_or(false).to_string(),
                        image["rating"]
                            .as_i64()
                            .map(|v| v.to_string())
                            .unwrap_or_default(),
                        image["note"].as_str().unwrap_or_default().to_string(),
                        serde_json::to_string(&image["tags"]).unwrap_or_else(|_| "[]".into()),
                        image["width"]
                            .as_u64()
                            .map(|v| v.to_string())
                            .unwrap_or_default(),
                        image["height"]
                            .as_u64()
                            .map(|v| v.to_string())
                            .unwrap_or_default(),
                        image["averageRgb"]
                            .as_u64()
                            .map(|v| v.to_string())
                            .unwrap_or_default(),
                    ])
                    .map_err(|error| format!("failed to write CSV row: {error}"))?;
            }
            writer
                .flush()
                .map_err(|error| format!("failed to finish CSV export: {error}"))?;
        }
        "taggerpack" => {
            return archive::write_taggerpack_with_privacy(
                destination,
                images,
                exported_at,
                include_originals,
                &privacy,
                filtered_count,
                |image_id| {
                    let resolved = request(
                        backend,
                        "images.original.resolve",
                        json!({"schemaVersion": 1, "imageId": image_id}),
                    )?;
                    Ok(PathBuf::from(
                        resolved["path"]
                            .as_str()
                            .ok_or("original path response is invalid")?,
                    ))
                },
            );
        }
        _ => return Err("unsupported image exchange format".into()),
    }
    Ok(ExchangeResult {
        image_count,
        imported_count: 0,
        failed_count: 0,
        filtered_count,
        failures: Vec::new(),
    })
}

#[cfg(test)]
#[path = "../data_exchange_tests.rs"]
mod tests;
