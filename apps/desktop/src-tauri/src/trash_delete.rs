use crate::backend_process::BackendState;
use serde::Serialize;
use serde_json::{Map, Value};
use std::path::{Path, PathBuf};
use tauri::State;

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct TrashFailure {
    pub(crate) image_id: String,
    pub(crate) path: Option<String>,
    pub(crate) message: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct TrashCatalogImagesResult {
    pub(crate) trashed_file_count: usize,
    pub(crate) removed_image_count: usize,
    pub(crate) failed_image_count: usize,
    pub(crate) complete: bool,
    pub(crate) failures: Vec<TrashFailure>,
}

#[cfg(any(
    target_os = "linux",
    target_os = "freebsd",
    target_os = "netbsd",
    target_os = "openbsd"
))]
fn percent_encode_trash_path(path: &Path) -> String {
    let bytes = path.as_os_str().as_encoded_bytes();
    let mut encoded = String::with_capacity(bytes.len());
    for &byte in bytes {
        let safe = byte.is_ascii_alphanumeric() || matches!(byte, b'/' | b'-' | b'_' | b'.' | b'~');
        if safe {
            encoded.push(byte as char);
        } else {
            encoded.push_str(&format!("%{byte:02X}"));
        }
    }
    encoded
}

#[cfg(any(
    target_os = "linux",
    target_os = "freebsd",
    target_os = "netbsd",
    target_os = "openbsd"
))]
fn resolve_freedesktop_trash_dir() -> Result<PathBuf, String> {
    if let Ok(xdg) = std::env::var("XDG_DATA_HOME") {
        let trimmed = xdg.trim();
        if !trimmed.is_empty() {
            return Ok(PathBuf::from(trimmed).join("Trash"));
        }
    }
    let home = std::env::var("HOME")
        .map_err(|_| "HOME environment variable is unavailable for Trash".to_string())?;
    Ok(PathBuf::from(home)
        .join(".local")
        .join("share")
        .join("Trash"))
}

#[cfg(any(
    target_os = "linux",
    target_os = "freebsd",
    target_os = "netbsd",
    target_os = "openbsd"
))]
fn move_to_freedesktop_trash(source: &Path, trash_root: &Path) -> Result<PathBuf, String> {
    use std::fs::{self, OpenOptions};
    use std::io::Write;

    let canonical = fs::canonicalize(source)
        .map_err(|error| format!("failed to locate file for trash: {error}"))?;
    if !canonical.is_file() {
        return Err("only regular image files can be moved to Trash".into());
    }
    let files_dir = trash_root.join("files");
    let info_dir = trash_root.join("info");
    fs::create_dir_all(&files_dir)
        .map_err(|error| format!("failed to create Trash/files directory: {error}"))?;
    fs::create_dir_all(&info_dir)
        .map_err(|error| format!("failed to create Trash/info directory: {error}"))?;

    let base_name = canonical
        .file_name()
        .and_then(|name| name.to_str())
        .filter(|name| !name.is_empty())
        .unwrap_or("image");
    let stem = canonical
        .file_stem()
        .and_then(|value| value.to_str())
        .filter(|value| !value.is_empty())
        .unwrap_or("image");
    let ext = canonical.extension().and_then(|value| value.to_str());

    let deletion_date = chrono::Local::now().format("%Y-%m-%dT%H:%M:%S").to_string();
    let encoded_path = percent_encode_trash_path(&canonical);
    let info_body = format!("[Trash Info]\nPath={encoded_path}\nDeletionDate={deletion_date}\n");

    // Reserve a unique .trashinfo entry atomically before moving the file.
    let mut reserved_name = None;
    for suffix in 0usize..10_000 {
        let candidate = if suffix == 0 {
            base_name.to_string()
        } else if let Some(ext) = ext {
            format!("{stem}.{suffix}.{ext}")
        } else {
            format!("{stem}.{suffix}")
        };
        let info_path = info_dir.join(format!("{candidate}.trashinfo"));
        let target_file = files_dir.join(&candidate);
        if target_file.exists() {
            continue;
        }
        match OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&info_path)
        {
            Ok(mut handle) => {
                if let Err(error) = handle
                    .write_all(info_body.as_bytes())
                    .and_then(|_| handle.sync_all())
                {
                    let _ = fs::remove_file(&info_path);
                    return Err(format!("failed to write Trash metadata: {error}"));
                }
                reserved_name = Some((candidate, info_path, target_file));
                break;
            }
            Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(error) => return Err(format!("failed to reserve Trash entry: {error}")),
        }
    }

    let (_name, info_path, target_file) =
        reserved_name.ok_or_else(|| "could not allocate unique Trash filename".to_string())?;

    if let Err(rename_error) = fs::rename(&canonical, &target_file) {
        // Cross-filesystem move fallback: copy, sync, then remove source.
        if let Err(copy_error) = fs::copy(&canonical, &target_file) {
            let _ = fs::remove_file(&target_file);
            let _ = fs::remove_file(&info_path);
            return Err(format!(
                "failed to move file to Trash (rename: {rename_error}; copy: {copy_error})"
            ));
        }
        if let Ok(file) = fs::File::open(&target_file) {
            let _ = file.sync_all();
        }
        if let Err(remove_error) = fs::remove_file(&canonical) {
            let _ = fs::remove_file(&target_file);
            let _ = fs::remove_file(&info_path);
            return Err(format!(
                "copied file to Trash but could not remove original: {remove_error}"
            ));
        }
    }

    Ok(target_file)
}

#[cfg(target_os = "windows")]
fn move_to_windows_recycle_bin(source: &Path) -> Result<(), String> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;

    #[repr(C)]
    struct ShFileOpStructW {
        hwnd: isize,
        w_func: u32,
        p_from: *const u16,
        p_to: *const u16,
        f_flags: u16,
        f_any_operations_aborted: i32,
        h_name_mappings: *mut std::ffi::c_void,
        lpsz_progress_title: *const u16,
    }

    #[link(name = "shell32")]
    extern "system" {
        fn SHFileOperationW(lp_file_op: *mut ShFileOpStructW) -> i32;
    }

    const FO_DELETE: u32 = 0x0003;
    const FOF_SILENT: u16 = 0x0004;
    const FOF_NOCONFIRMATION: u16 = 0x0010;
    const FOF_ALLOWUNDO: u16 = 0x0040;
    const FOF_NOERRORUI: u16 = 0x0400;

    let canonical = std::fs::canonicalize(source)
        .map_err(|error| format!("failed to locate file for Recycle Bin: {error}"))?;
    if !canonical.is_file() {
        return Err("only regular image files can be moved to the Recycle Bin".into());
    }
    // Strip extended-length \\?\ prefix because SHFileOperationW rejects it.
    let raw = canonical.to_string_lossy();
    let clean = raw.strip_prefix(r"\\?\").unwrap_or(&raw);
    let mut wide: Vec<u16> = OsStr::new(clean).encode_wide().collect();
    wide.push(0);
    wide.push(0); // SHFileOperationW requires double-null-terminated pFrom.

    let mut op = ShFileOpStructW {
        hwnd: 0,
        w_func: FO_DELETE,
        p_from: wide.as_ptr(),
        p_to: std::ptr::null(),
        f_flags: FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI,
        f_any_operations_aborted: 0,
        h_name_mappings: std::ptr::null_mut(),
        lpsz_progress_title: std::ptr::null(),
    };
    let status = unsafe { SHFileOperationW(&mut op) };
    if status != 0 || op.f_any_operations_aborted != 0 {
        return Err(format!(
            "Windows Recycle Bin operation failed (code {status})"
        ));
    }
    Ok(())
}

#[cfg(target_os = "macos")]
fn move_to_macos_trash(source: &Path) -> Result<(), String> {
    let canonical = std::fs::canonicalize(source)
        .map_err(|error| format!("failed to locate file for Trash: {error}"))?;
    if !canonical.is_file() {
        return Err("only regular image files can be moved to Trash".into());
    }
    let home = std::env::var("HOME")
        .map_err(|_| "HOME environment variable is unavailable for Trash".to_string())?;
    let trash_dir = PathBuf::from(home).join(".Trash");
    std::fs::create_dir_all(&trash_dir)
        .map_err(|error| format!("failed to prepare ~/.Trash: {error}"))?;
    let base_name = canonical
        .file_name()
        .and_then(|name| name.to_str())
        .unwrap_or("image");
    let stem = canonical
        .file_stem()
        .and_then(|value| value.to_str())
        .unwrap_or("image");
    let ext = canonical.extension().and_then(|value| value.to_str());
    for suffix in 0usize..10_000 {
        let candidate = if suffix == 0 {
            base_name.to_string()
        } else if let Some(ext) = ext {
            format!("{stem}.{suffix}.{ext}")
        } else {
            format!("{stem}.{suffix}")
        };
        let target = trash_dir.join(candidate);
        if target.exists() {
            continue;
        }
        std::fs::rename(&canonical, &target)
            .map_err(|error| format!("failed to move file to ~/.Trash: {error}"))?;
        return Ok(());
    }
    Err("could not allocate unique filename in ~/.Trash".into())
}

#[tauri::command]
pub(crate) fn system_trash_available() -> bool {
    !crate::running_in_flatpak()
}

pub(crate) fn move_file_to_os_trash(path: &Path) -> Result<(), String> {
    if !system_trash_available() {
        return Err("System Trash is unavailable in this Flatpak build".into());
    }
    #[cfg(any(
        target_os = "linux",
        target_os = "freebsd",
        target_os = "netbsd",
        target_os = "openbsd"
    ))]
    {
        let trash_root = resolve_freedesktop_trash_dir()?;
        move_to_freedesktop_trash(path, &trash_root)?;
        Ok(())
    }
    #[cfg(target_os = "windows")]
    {
        move_to_windows_recycle_bin(path)
    }
    #[cfg(target_os = "macos")]
    {
        move_to_macos_trash(path)
    }
}

fn index_removal_params(image_ids: &[String], dry_run: bool) -> Map<String, Value> {
    let mut params = Map::new();
    params.insert("schemaVersion".into(), Value::from(1));
    params.insert(
        "imageIds".into(),
        Value::Array(image_ids.iter().cloned().map(Value::String).collect()),
    );
    params.insert(
        "confirmation".into(),
        Value::from("removeFromIndexKeepFiles"),
    );
    if dry_run {
        params.insert("dryRun".into(), Value::Bool(true));
    }
    params
}

#[tauri::command]
pub(crate) async fn trash_catalog_images(
    backend: State<'_, BackendState>,
    image_ids: Vec<String>,
) -> Result<TrashCatalogImagesResult, String> {
    if image_ids.is_empty() {
        return Err("imageIds must not be empty".into());
    }
    if image_ids.len() > 10_000 {
        return Err("cannot trash more than 10000 images at once".into());
    }
    for id in &image_ids {
        uuid::Uuid::parse_str(id).map_err(|_| format!("invalid image ID: {id}"))?;
    }
    if !system_trash_available() {
        return Err("system Trash is not available in this environment".into());
    }
    let handle = backend.handle.clone();
    let restart_lock = std::sync::Arc::clone(&backend.restart_lock);
    tauri::async_runtime::spawn_blocking(move || {
        let _lock = restart_lock
            .lock()
            .map_err(|_| "local backend restart lock is unavailable".to_string())?;
        // Check the entire request before moving any files. Revalidate on
        // commit; a separate CLI process can still queue work in between.
        for chunk in image_ids.chunks(500) {
            handle.request("images.removeFromIndex", index_removal_params(chunk, true))?;
        }
        let mut trashed_ids = Vec::new();
        let mut failures = Vec::new();

        for image_id in &image_ids {
            let mut resolve_params = Map::new();
            resolve_params.insert("schemaVersion".into(), Value::from(1));
            resolve_params.insert("imageId".into(), Value::from(image_id.as_str()));
            let resolved = match handle.request("images.original.resolve", resolve_params) {
                Ok(value) => value,
                Err(message) => {
                    failures.push(TrashFailure {
                        image_id: image_id.clone(),
                        path: None,
                        message,
                    });
                    continue;
                }
            };
            let Some(path_str) = resolved.get("path").and_then(Value::as_str) else {
                failures.push(TrashFailure {
                    image_id: image_id.clone(),
                    path: None,
                    message: "backend did not return a valid file path".into(),
                });
                continue;
            };
            let path = PathBuf::from(path_str);
            match move_file_to_os_trash(&path) {
                Ok(()) => trashed_ids.push(image_id.clone()),
                Err(message) => failures.push(TrashFailure {
                    image_id: image_id.clone(),
                    path: Some(path_str.to_string()),
                    message,
                }),
            }
        }

        let trashed_file_count = trashed_ids.len();
        let mut removed_image_count = 0usize;
        for chunk in trashed_ids.chunks(500) {
            match handle.request("images.removeFromIndex", index_removal_params(chunk, false)) {
                Ok(response) => {
                    removed_image_count += response
                        .get("removedImageCount")
                        .and_then(Value::as_u64)
                        .unwrap_or(chunk.len() as u64)
                        as usize;
                }
                Err(message) => {
                    for id in chunk {
                        failures.push(TrashFailure {
                            image_id: id.clone(),
                            path: None,
                            message: format!(
                                "moved file to Trash but failed to remove catalog entry: {message}"
                            ),
                        });
                    }
                }
            }
        }

        let failed_image_count = failures.len();
        Ok(TrashCatalogImagesResult {
            trashed_file_count,
            removed_image_count,
            failed_image_count,
            complete: failed_image_count == 0,
            failures,
        })
    })
    .await
    .map_err(|error| error.to_string())?
}

#[cfg(test)]
mod tests {
    #[cfg(any(
        target_os = "linux",
        target_os = "freebsd",
        target_os = "netbsd",
        target_os = "openbsd"
    ))]
    #[test]
    fn freedesktop_trash_moves_file_writes_trashinfo_and_handles_collisions() {
        use super::{move_to_freedesktop_trash, percent_encode_trash_path};
        use std::fs;

        let dir = tempfile::tempdir().expect("temp dir should create");
        let trash_root = dir.path().join("Trash");
        let src_a = dir.path().join("folder a");
        let src_b = dir.path().join("folder b");
        fs::create_dir_all(&src_a).unwrap();
        fs::create_dir_all(&src_b).unwrap();

        let file_a = src_a.join("my photo #1.png");
        let file_b = src_b.join("my photo #1.png");
        fs::write(&file_a, b"first-image").unwrap();
        fs::write(&file_b, b"second-image").unwrap();

        let trashed_a = move_to_freedesktop_trash(&file_a, &trash_root).expect("first trash move");
        assert!(!file_a.exists());
        assert_eq!(fs::read(&trashed_a).unwrap(), b"first-image");
        let info_a = fs::read_to_string(trash_root.join("info").join("my photo #1.png.trashinfo"))
            .expect("trashinfo should exist");
        assert!(info_a.contains("[Trash Info]\nPath="));
        assert!(info_a.contains("%20"));
        assert!(info_a.contains("%23"));
        assert!(info_a.contains("DeletionDate="));

        let trashed_b =
            move_to_freedesktop_trash(&file_b, &trash_root).expect("collision trash move");
        assert!(!file_b.exists());
        assert_ne!(trashed_a, trashed_b);
        assert_eq!(fs::read(&trashed_b).unwrap(), b"second-image");
        assert!(trashed_b
            .file_name()
            .and_then(|n| n.to_str())
            .is_some_and(|n| n == "my photo #1.1.png"));
        assert!(percent_encode_trash_path(&dir.path().join("a b.png")).contains("a%20b.png"));
    }
}
