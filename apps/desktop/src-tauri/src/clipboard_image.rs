use std::path::{Path, PathBuf};

use serde::Serialize;
use tauri::{image::Image, AppHandle};
use tauri_plugin_clipboard_manager::ClipboardExt;

const MAX_CLIPBOARD_IMAGE_PIXELS: u64 = 100_000_000;

const SUPPORTED_IMAGE_EXTENSIONS: &[&str] = &[
    "png", "jpg", "jpeg", "webp", "gif", "bmp", "tif", "tiff", "avif",
];

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct DroppedPathsSummary {
    pub(crate) directories: Vec<String>,
    pub(crate) image_files: Vec<String>,
    pub(crate) unsupported_count: usize,
}

pub(crate) fn is_supported_image_path(path: &Path) -> bool {
    path.extension()
        .and_then(|ext| ext.to_str())
        .map(|ext| {
            let lower = ext.to_ascii_lowercase();
            SUPPORTED_IMAGE_EXTENSIONS.contains(&lower.as_str())
        })
        .unwrap_or(false)
}

pub(crate) fn classify_dropped_paths_inner(paths: &[String]) -> DroppedPathsSummary {
    let mut directories = Vec::new();
    let mut image_files = Vec::new();
    let mut unsupported_count = 0usize;

    for raw in paths {
        let trimmed = raw.trim();
        if trimmed.is_empty() {
            continue;
        }
        let path = PathBuf::from(trimmed);
        if !path.is_absolute() {
            unsupported_count += 1;
            continue;
        }
        if path.is_dir() {
            directories.push(path.to_string_lossy().into_owned());
        } else if path.is_file() && is_supported_image_path(&path) {
            image_files.push(path.to_string_lossy().into_owned());
        } else {
            unsupported_count += 1;
        }
    }

    DroppedPathsSummary {
        directories,
        image_files,
        unsupported_count,
    }
}

pub(crate) fn decode_image_for_clipboard(path: &Path) -> Result<(u32, u32, Vec<u8>), String> {
    if !path.is_absolute() {
        return Err("image path must be absolute".into());
    }
    if !path.is_file() {
        return Err("image file does not exist".into());
    }
    let reader = image::ImageReader::open(path)
        .map_err(|error| format!("failed to open image: {error}"))?
        .with_guessed_format()
        .map_err(|error| format!("failed to detect image format: {error}"))?;
    let (width, height) = reader
        .into_dimensions()
        .map_err(|error| format!("failed to inspect image dimensions: {error}"))?;
    if width == 0 || height == 0 {
        return Err("image dimensions are empty".into());
    }
    if u64::from(width) * u64::from(height) > MAX_CLIPBOARD_IMAGE_PIXELS {
        return Err("image exceeds clipboard copy size limit (100 MP)".into());
    }
    let decoded = image::ImageReader::open(path)
        .map_err(|error| format!("failed to open image: {error}"))?
        .with_guessed_format()
        .map_err(|error| format!("failed to detect image format: {error}"))?
        .decode()
        .map_err(|error| format!("failed to decode image for clipboard: {error}"))?;
    let rgba = decoded.to_rgba8();
    Ok((rgba.width(), rgba.height(), rgba.into_raw()))
}

#[tauri::command]
pub(crate) async fn copy_image_to_clipboard(app: AppHandle, path: String) -> Result<(), String> {
    let target = PathBuf::from(path);
    let (width, height, rgba) =
        tauri::async_runtime::spawn_blocking(move || decode_image_for_clipboard(&target))
            .await
            .map_err(|error| format!("clipboard decode task failed: {error}"))??;
    let image = Image::new_owned(rgba, width, height);
    app.clipboard()
        .write_image(&image)
        .map_err(|error| format!("failed to write image to system clipboard: {error}"))
}

#[tauri::command]
pub(crate) async fn classify_dropped_paths(
    paths: Vec<String>,
) -> Result<DroppedPathsSummary, String> {
    tauri::async_runtime::spawn_blocking(move || classify_dropped_paths_inner(&paths))
        .await
        .map_err(|error| error.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn classify_dropped_paths_separates_dirs_images_and_unsupported() {
        let dir = tempfile::tempdir().expect("tempdir");
        let sub = dir.path().join("album");
        std::fs::create_dir(&sub).unwrap();
        let png = dir.path().join("photo.PNG");
        let txt = dir.path().join("notes.txt");
        std::fs::write(&png, b"fake").unwrap();
        std::fs::write(&txt, b"hello").unwrap();

        let summary = classify_dropped_paths_inner(&[
            sub.to_string_lossy().into_owned(),
            png.to_string_lossy().into_owned(),
            txt.to_string_lossy().into_owned(),
            "relative/path.png".into(),
        ]);
        assert_eq!(summary.directories.len(), 1);
        assert_eq!(summary.image_files.len(), 1);
        assert_eq!(summary.unsupported_count, 2);
    }

    #[test]
    fn decode_image_for_clipboard_decodes_valid_png_and_rejects_missing() {
        let dir = tempfile::tempdir().expect("tempdir");
        let missing = dir.path().join("missing.png");
        assert!(decode_image_for_clipboard(&missing).is_err());

        let img_path = dir.path().join("sample.png");
        let mut img = image::RgbaImage::new(4, 3);
        img.put_pixel(0, 0, image::Rgba([255, 0, 128, 255]));
        img.save(&img_path).expect("save png");

        let (w, h, rgba) = decode_image_for_clipboard(&img_path).expect("decode png");
        assert_eq!((w, h), (4, 3));
        assert_eq!(rgba.len(), 4 * 3 * 4);
        assert_eq!(&rgba[0..4], &[255, 0, 128, 255]);
    }
}
