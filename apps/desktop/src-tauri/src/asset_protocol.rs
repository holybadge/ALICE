use crate::backend_process::BackendState;
use serde_json::{Map, Value};
use std::path::{Path, PathBuf};

pub(crate) fn image_content_type(path: &Path) -> &'static str {
    match path
        .extension()
        .and_then(|value| value.to_str())
        .map(str::to_ascii_lowercase)
        .as_deref()
    {
        Some("jpg" | "jpeg") => "image/jpeg",
        Some("png") => "image/png",
        Some("gif") => "image/gif",
        Some("webp") => "image/webp",
        Some("bmp") => "image/bmp",
        Some("tif" | "tiff") => "image/tiff",
        _ => "application/octet-stream",
    }
}

pub(crate) fn protocol_error(
    status: tauri::http::StatusCode,
    message: &str,
) -> tauri::http::Response<Vec<u8>> {
    tauri::http::Response::builder()
        .status(status)
        .header(
            tauri::http::header::CONTENT_TYPE,
            "text/plain; charset=utf-8",
        )
        .body(message.as_bytes().to_vec())
        .expect("static protocol error response must be valid")
}

#[derive(Debug, PartialEq, Eq)]
pub(crate) enum TaggerAssetRoute {
    Original { image_id: String },
    Thumbnail { profile: String, image_id: String },
}

pub(crate) fn parse_tagger_asset_route(raw_path: &str) -> Result<TaggerAssetRoute, &'static str> {
    let decoded = raw_path
        .trim_start_matches('/')
        .replace("%2F", "/")
        .replace("%2f", "/");
    let segments: Vec<&str> = decoded.split('/').filter(|part| !part.is_empty()).collect();
    match segments.as_slice() {
        [image_id] => {
            if uuid::Uuid::parse_str(image_id).is_err() {
                return Err("invalid image identity");
            }
            Ok(TaggerAssetRoute::Original {
                image_id: (*image_id).to_string(),
            })
        }
        ["thumbnail", profile, image_id] => {
            if !matches!(*profile, "economy" | "balanced" | "quality") {
                return Err("invalid thumbnail profile");
            }
            if uuid::Uuid::parse_str(image_id).is_err() {
                return Err("invalid image identity");
            }
            Ok(TaggerAssetRoute::Thumbnail {
                profile: (*profile).to_string(),
                image_id: (*image_id).to_string(),
            })
        }
        _ => Err("invalid asset route"),
    }
}

pub(crate) fn handle_tagger_asset_request(
    state: &BackendState,
    uri_path: &str,
) -> tauri::http::Response<Vec<u8>> {
    let route = match parse_tagger_asset_route(uri_path) {
        Ok(route) => route,
        Err(message) => {
            return protocol_error(tauri::http::StatusCode::BAD_REQUEST, message);
        }
    };
    match route {
        TaggerAssetRoute::Original { image_id } => {
            let mut params = Map::new();
            params.insert("schemaVersion".into(), Value::from(1));
            params.insert("imageId".into(), Value::from(image_id));
            let resolved = match state.handle.request("images.original.resolve", params) {
                Ok(value) => value,
                Err(_) => {
                    return protocol_error(
                        tauri::http::StatusCode::NOT_FOUND,
                        "image is unavailable",
                    )
                }
            };
            let Some(path) = resolved
                .get("path")
                .and_then(Value::as_str)
                .map(PathBuf::from)
            else {
                return protocol_error(
                    tauri::http::StatusCode::INTERNAL_SERVER_ERROR,
                    "invalid asset response",
                );
            };
            let expected_size = resolved.get("fileSize").and_then(Value::as_u64);
            let bytes = match std::fs::read(&path) {
                Ok(bytes) if expected_size.is_none_or(|size| size == bytes.len() as u64) => bytes,
                _ => {
                    return protocol_error(
                        tauri::http::StatusCode::NOT_FOUND,
                        "image changed or is unavailable",
                    )
                }
            };
            tauri::http::Response::builder()
                .status(tauri::http::StatusCode::OK)
                .header(tauri::http::header::CONTENT_TYPE, image_content_type(&path))
                .header(tauri::http::header::CACHE_CONTROL, "private, no-store")
                .body(bytes)
                .expect("image protocol response must be valid")
        }
        TaggerAssetRoute::Thumbnail { profile, image_id } => {
            let mut params = Map::new();
            params.insert("schemaVersion".into(), Value::from(1));
            params.insert("imageId".into(), Value::from(image_id));
            params.insert("profile".into(), Value::from(profile));
            let resolved = match state.handle.request("thumbnails.resolve", params) {
                Ok(value) => value,
                Err(_) => {
                    return protocol_error(
                        tauri::http::StatusCode::NOT_FOUND,
                        "thumbnail is unavailable",
                    )
                }
            };
            if !resolved
                .get("ready")
                .and_then(Value::as_bool)
                .unwrap_or(false)
            {
                return protocol_error(
                    tauri::http::StatusCode::NOT_FOUND,
                    "thumbnail is not ready",
                );
            }
            let Some(path) = resolved
                .get("path")
                .and_then(Value::as_str)
                .map(PathBuf::from)
            else {
                return protocol_error(
                    tauri::http::StatusCode::INTERNAL_SERVER_ERROR,
                    "invalid thumbnail asset response",
                );
            };
            let mime_type = resolved
                .get("mimeType")
                .and_then(Value::as_str)
                .unwrap_or("image/jpeg");
            let expected_size = resolved.get("fileSize").and_then(Value::as_u64);
            let bytes = match std::fs::read(&path) {
                Ok(bytes) if expected_size.is_none_or(|size| size == bytes.len() as u64) => bytes,
                _ => {
                    return protocol_error(
                        tauri::http::StatusCode::NOT_FOUND,
                        "thumbnail changed or is unavailable",
                    )
                }
            };
            tauri::http::Response::builder()
                .status(tauri::http::StatusCode::OK)
                .header(tauri::http::header::CONTENT_TYPE, mime_type)
                .header(tauri::http::header::CACHE_CONTROL, "private, max-age=600")
                .body(bytes)
                .expect("thumbnail protocol response must be valid")
        }
    }
}
