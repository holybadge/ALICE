#![cfg_attr(
    all(target_os = "windows", not(debug_assertions)),
    windows_subsystem = "windows"
)]
mod asset_protocol;
mod backend_process;
mod catalog_backup;
mod clipboard_image;
mod data_exchange;
mod directory_watch;
mod inference_runtime;
mod model_downloader;
mod native_viewer;
mod native_viewer_host;
mod single_instance;
mod tag_translations;
mod trash_delete;
mod update_check;
#[cfg(target_os = "windows")]
mod windows_startup;

use asset_protocol::handle_tagger_asset_request;
#[cfg(test)]
use asset_protocol::{parse_tagger_asset_route, TaggerAssetRoute};
use backend_process::{
    allowed_methods, bundled_runtime_library_dir, hot_restart_sidecar, sidecar_path, BackendHandle,
    BackendProcess, BackendState,
};
#[cfg(test)]
use backend_process::{debug_cuda_runtime_library_dir_from_root, BackendEvent};
use catalog_backup::{catalog_backup_create, catalog_backup_inspect, catalog_backup_restore};
use clipboard_image::{classify_dropped_paths, copy_image_to_clipboard};
#[cfg(test)]
use directory_watch::parse_watched_directories;
use directory_watch::{DirectoryWatchState, WatchedDirectoryStatus};
use model_downloader::{
    cancel_model_download, download_model_package, list_downloadable_models, ModelDownloadState,
};
use native_viewer_host::{native_preview_open, native_preview_theme, NativeViewerState};
use serde_json::{Map, Value};
use single_instance::SingleInstanceGuard;
use std::{
    path::PathBuf,
    sync::{Arc, Mutex},
};
use tag_translations::{
    tag_translations_get_custom, tag_translations_import_custom, tag_translations_reset_custom,
    tag_translations_set_language, TagTranslationState,
};
use tauri::{AppHandle, Manager, State};
use trash_delete::trash_catalog_images;
use update_check::UpdateCheckResult;

struct DataExchangeState {
    backend: BackendHandle,
    data_dir: PathBuf,
}

#[derive(Clone, Debug, serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct StorageModeInfo {
    portable: bool,
    data_dir: String,
    reason: String,
    marker_path: Option<String>,
}

fn resolve_data_dir(
    executable: &std::path::Path,
    standard_dir: PathBuf,
    env_override: Option<std::ffi::OsString>,
) -> (PathBuf, StorageModeInfo) {
    let exe_dir = executable.parent().map(std::path::Path::to_path_buf);
    let marker_path = exe_dir
        .as_ref()
        .map(|dir| dir.join("portable.flag").display().to_string());

    if let Some(raw_env) = env_override {
        let trimmed = raw_env.to_string_lossy().trim().to_string();
        if !trimmed.is_empty() {
            let candidate = PathBuf::from(&trimmed);
            if candidate.is_absolute() {
                let info = StorageModeInfo {
                    portable: true,
                    data_dir: candidate.display().to_string(),
                    reason: "env".into(),
                    marker_path,
                };
                return (candidate, info);
            }
        }
    }

    if let Some(dir) = &exe_dir {
        if dir.join("portable.flag").exists() || dir.join("alice-portable").exists() {
            let data_dir = dir.join("alice-data");
            let info = StorageModeInfo {
                portable: true,
                data_dir: data_dir.display().to_string(),
                reason: "marker".into(),
                marker_path,
            };
            return (data_dir, info);
        }
        let existing_portable = dir.join("alice-data");
        if existing_portable.is_dir() {
            let info = StorageModeInfo {
                portable: true,
                data_dir: existing_portable.display().to_string(),
                reason: "directory".into(),
                marker_path,
            };
            return (existing_portable, info);
        }
    }

    let info = StorageModeInfo {
        portable: false,
        data_dir: standard_dir.display().to_string(),
        reason: "standard".into(),
        marker_path,
    };
    (standard_dir, info)
}

#[tauri::command]
fn storage_mode_info(state: State<'_, StorageModeInfo>) -> StorageModeInfo {
    state.inner().clone()
}

// Only preview a file chosen by the native dialog. Do not give the webview
// unrestricted local file access or import anything before the user saves.
#[tauri::command]
async fn choose_collection_cover(
    app: tauri::AppHandle,
) -> Result<Option<(String, String)>, String> {
    use base64::{engine::general_purpose::STANDARD, Engine};
    use tauri_plugin_dialog::DialogExt;
    tauri::async_runtime::spawn_blocking(move || {
        let Some(file) = app
            .dialog()
            .file()
            .add_filter("图片", &["jpg", "jpeg", "png", "gif", "webp"])
            .blocking_pick_file()
        else {
            return Ok(None);
        };
        let path = file.into_path().map_err(|_| "无法读取所选文件的路径。")?;
        let image =
            native_viewer::decode_image(&path).map_err(|_| "无法解码封面，请选择其他图片。")?;
        let mut bytes = std::io::Cursor::new(Vec::new());
        image
            .thumbnail(320, 320)
            .write_to(&mut bytes, image::ImageFormat::Png)
            .map_err(|_| "无法生成封面预览。")?;
        let preview = format!(
            "data:image/png;base64,{}",
            STANDARD.encode(bytes.into_inner())
        );
        Ok(Some((
            path.to_str().ok_or("不支持此路径。")?.to_owned(),
            preview,
        )))
    })
    .await
    .map_err(|_| "封面预览失败。".to_string())?
}

#[tauri::command]
fn create_uuid_v7() -> String {
    uuid::Uuid::now_v7().to_string()
}

#[tauri::command]
fn restart_application(app: AppHandle) {
    app.restart();
}

#[tauri::command]
async fn watch_directory(
    state: State<'_, DirectoryWatchState>,
    path: PathBuf,
    collection_id: Option<String>,
) -> Result<WatchedDirectoryStatus, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || state.watch_directory(path, collection_id))
        .await
        .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn list_watched_directories(
    state: State<'_, DirectoryWatchState>,
) -> Result<Vec<WatchedDirectoryStatus>, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || state.list_statuses())
        .await
        .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn unwatch_directory(
    state: State<'_, DirectoryWatchState>,
    path: PathBuf,
) -> Result<(), String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || state.unwatch_directory(path))
        .await
        .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn set_watched_directory_paused(
    state: State<'_, DirectoryWatchState>,
    path: PathBuf,
    paused: bool,
) -> Result<WatchedDirectoryStatus, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || state.set_paused(path, paused))
        .await
        .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn sync_watched_directory_now(
    state: State<'_, DirectoryWatchState>,
    path: PathBuf,
) -> Result<WatchedDirectoryStatus, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || state.sync_now(path))
        .await
        .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn check_for_updates(app: AppHandle) -> Result<UpdateCheckResult, String> {
    let current_version = app.package_info().version.to_string();
    tauri::async_runtime::spawn_blocking(move || {
        update_check::check_latest_release(&current_version)
    })
    .await
    .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn export_catalog_data(
    state: State<'_, DataExchangeState>,
    destination: PathBuf,
    format: String,
    collection_id: Option<String>,
    include_originals: bool,
    privacy: Option<data_exchange::ExportPrivacyOptions>,
) -> Result<data_exchange::ExchangeResult, String> {
    let backend = state.backend.clone();
    let privacy = privacy.unwrap_or_default();
    tauri::async_runtime::spawn_blocking(move || {
        data_exchange::export_data(
            &backend,
            &destination,
            &format,
            collection_id.as_deref(),
            include_originals,
            privacy,
        )
    })
    .await
    .map_err(|error| format!("failed to complete catalog export: {error}"))?
}

#[tauri::command]
async fn import_catalog_data(
    state: State<'_, DataExchangeState>,
    source: PathBuf,
    collection_id: Option<String>,
    overwrite_hashes: Option<Vec<String>>,
    conflict_policy: Option<data_exchange::TagConflictPolicy>,
) -> Result<data_exchange::ExchangeResult, String> {
    let backend = state.backend.clone();
    let data_dir = state.data_dir.clone();
    let overwrite_hashes = overwrite_hashes
        .unwrap_or_default()
        .into_iter()
        .collect::<std::collections::HashSet<_>>();
    let conflict_policy = conflict_policy.unwrap_or_default();
    tauri::async_runtime::spawn_blocking(move || {
        data_exchange::import_data(
            &backend,
            &data_dir,
            &source,
            collection_id.as_deref(),
            &overwrite_hashes,
            conflict_policy,
        )
    })
    .await
    .map_err(|error| format!("failed to complete catalog import: {error}"))?
}

#[tauri::command]
async fn preview_catalog_import(
    state: State<'_, DataExchangeState>,
    source: PathBuf,
) -> Result<data_exchange::ImportPreview, String> {
    let backend = state.backend.clone();
    let data_dir = state.data_dir.clone();
    tauri::async_runtime::spawn_blocking(move || {
        data_exchange::preview_taggerpack(&backend, &data_dir, &source)
    })
    .await
    .map_err(|error| format!("failed to preview catalog import: {error}"))?
}

#[tauri::command]
async fn backend_request(
    state: State<'_, BackendState>,
    method: String,
    params: Map<String, Value>,
) -> Result<Value, String> {
    if !allowed_methods().contains(method.as_str()) {
        return Err("frontend requested a method outside the allowlist".into());
    }
    // Tauri executes synchronous commands on the window thread. Waiting for
    // catalog/model/thumbnail RPCs there freezes native window input as well
    // as the WebView, even though JavaScript receives a Promise.
    let backend = state.inner().handle.clone();
    tauri::async_runtime::spawn_blocking(move || backend.request(&method, params))
        .await
        .map_err(|error| format!("failed to complete backend request: {error}"))?
}

#[tauri::command]
async fn restart_backend(
    app: AppHandle,
    runtime: State<'_, Arc<inference_runtime::RuntimeState>>,
) -> Result<inference_runtime::RuntimeStatus, String> {
    let runtime = Arc::clone(runtime.inner());
    let app_for_task = app.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let backend_state = app_for_task.state::<BackendState>();
        hot_restart_sidecar(&app_for_task, &backend_state, &runtime)
    })
    .await
    .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn inference_runtime_status(
    state: State<'_, Arc<inference_runtime::RuntimeState>>,
) -> Result<inference_runtime::RuntimeStatus, String> {
    let runtime = Arc::clone(state.inner());
    tauri::async_runtime::spawn_blocking(move || runtime.status())
        .await
        .map_err(|error| error.to_string())
}

#[tauri::command]
async fn install_cuda_runtime(
    app: AppHandle,
    state: State<'_, Arc<inference_runtime::RuntimeState>>,
    source: PathBuf,
) -> Result<inference_runtime::RuntimeStatus, String> {
    let runtime = Arc::clone(state.inner());
    tauri::async_runtime::spawn_blocking(move || {
        let _installed = runtime.install(&source)?;
        let backend_state = app.state::<BackendState>();
        hot_restart_sidecar(&app, &backend_state, &runtime)
    })
    .await
    .map_err(|error| error.to_string())?
}

#[tauri::command]
async fn use_bundled_inference_runtime(
    app: AppHandle,
    state: State<'_, Arc<inference_runtime::RuntimeState>>,
) -> Result<inference_runtime::RuntimeStatus, String> {
    let runtime = Arc::clone(state.inner());
    tauri::async_runtime::spawn_blocking(move || {
        let _updated = runtime.use_bundled()?;
        let backend_state = app.state::<BackendState>();
        hot_restart_sidecar(&app, &backend_state, &runtime)
    })
    .await
    .map_err(|error| error.to_string())?
}

pub(crate) fn running_in_flatpak() -> bool {
    cfg!(target_os = "linux") && std::path::Path::new("/.flatpak-info").is_file()
}

fn main() {
    let arguments = std::env::args().collect::<Vec<_>>();
    if arguments
        .iter()
        .any(|argument| argument == "--tagger-native-viewer")
    {
        let bounds = native_viewer::StartupBounds::from_args(&arguments);
        if let Err(error) = native_viewer::run(bounds) {
            eprintln!("native viewer failed: {error}");
            std::process::exit(1);
        }
        return;
    }
    let check_backend = arguments.iter().any(|arg| arg == "--check-backend");
    #[cfg(target_os = "linux")]
    std::env::set_var("WEBKIT_DISABLE_DMABUF_RENDERER", "1");
    #[allow(unused_mut)]
    let mut context = tauri::generate_context!();
    #[cfg(target_os = "windows")]
    if let Err(error) = windows_startup::configure_webview2_runtime(context.config_mut()) {
        eprintln!("ALICE cannot start WebView2: {error}");
        std::process::exit(1);
    }
    tauri::Builder::default()
        .register_uri_scheme_protocol("tagger-asset", |context, request| {
            let state = context.app_handle().state::<BackendState>();
            handle_tagger_asset_request(&state, request.uri().path())
        })
        .plugin(tauri_plugin_dialog::init())
        .plugin(tauri_plugin_clipboard_manager::init())
        .plugin(tauri_plugin_opener::init())
        .on_window_event(|window, event| {
            if window.label() == "main"
                && matches!(
                    event,
                    tauri::WindowEvent::CloseRequested { .. } | tauri::WindowEvent::Destroyed
                )
            {
                if let Some(viewers) = window
                    .app_handle()
                    .try_state::<NativeViewerState>()
                {
                    if let Ok(mut viewers) = viewers.0.lock() {
                        viewers.clear();
                    }
                }
                // Async requests retain an Arc while awaiting the backend.
                // Stop it explicitly so closing during catalog loading also
                // wakes those requests and cannot leave an orphan sidecar.
                if let Some(backend) = window.app_handle().try_state::<BackendState>() {
                    backend.handle.stop();
                }
            }
            if window.label() != "main"
                || !matches!(
                    event,
                    tauri::WindowEvent::Moved(_) | tauri::WindowEvent::ScaleFactorChanged { .. }
                )
            {
                return;
            }
            let (Ok(position), Ok(size), Ok(monitors)) = (
                window.outer_position(),
                window.outer_size(),
                window.available_monitors(),
            ) else {
                return;
            };
            let window_left = i64::from(position.x);
            let window_top = i64::from(position.y);
            let window_right = window_left + i64::from(size.width);
            let window_bottom = window_top + i64::from(size.height);
            let Some(monitor) = monitors.into_iter().max_by_key(|monitor| {
                let monitor_position = monitor.position();
                let monitor_size = monitor.size();
                let left = window_left.max(i64::from(monitor_position.x));
                let top = window_top.max(i64::from(monitor_position.y));
                let right =
                    window_right.min(i64::from(monitor_position.x) + i64::from(monitor_size.width));
                let bottom = window_bottom
                    .min(i64::from(monitor_position.y) + i64::from(monitor_size.height));
                right.saturating_sub(left).max(0) * bottom.saturating_sub(top).max(0)
            }) else {
                return;
            };
            let work_area = monitor.work_area();
            let payload = serde_json::json!({
                "workAreaWidth": work_area.size.width,
                "scaleFactor": monitor.scale_factor(),
            });
            if let Some(webview) = window.app_handle().get_webview_window("main") {
                let _ = webview.eval(format!(
                    "window.dispatchEvent(new CustomEvent('tagger-main-display-changed', {{ detail: {payload} }}));"
                ));
            }
        })
        .setup(move |app| {
            let standard_data_dir = app
                .path()
                .app_data_dir()
                .map_err(|error| format!("application data directory is unavailable: {error}"))?;
            let executable = std::env::current_exe()?;
            let (data_dir, storage_info) = resolve_data_dir(
                &executable,
                standard_data_dir,
                std::env::var_os("ALICE_PORTABLE_DIR"),
            );
            std::fs::create_dir_all(&data_dir)?;
            let bundled_runtime = bundled_runtime_library_dir(app.handle());
            let runtime = inference_runtime::RuntimeState::new(
                data_dir.clone(),
                sidecar_path(&executable).map_err(std::io::Error::other)?,
                bundled_runtime.clone(),
            );
            runtime.prepare_startup();
            let runtime_library_dir = runtime.active_directory().or_else(|| bundled_runtime.clone());
            let instance_guard =
                SingleInstanceGuard::acquire(&data_dir).map_err(std::io::Error::other)?;
            let backend = BackendHandle::new(Arc::new(
                BackendProcess::start(
                    app.handle().clone(),
                    &runtime.sidecar(),
                    &data_dir.join("catalog.sqlite3"),
                    runtime_library_dir.as_deref(),
                )
                .map_err(std::io::Error::other)?,
            ));
            if check_backend {
                let process = backend.current();
                let result = process.verify_catalog_ready(std::time::Duration::from_secs(15));
                process.graceful_stop(std::time::Duration::from_secs(5));
                result.map_err(std::io::Error::other)?;
                println!("ALICE desktop backend check passed");
                app.handle().exit(0);
                return Ok(());
            }
            let watcher = DirectoryWatchState::start(
                data_dir.join("watched-directories.json"),
                backend.clone(),
            )
            .map_err(std::io::Error::other)?;
            app.manage(instance_guard);
            app.manage(storage_info);
            app.manage(BackendState {
                handle: backend.clone(),
                data_dir: data_dir.clone(),
                bundled_runtime,
                restart_lock: Arc::new(Mutex::new(())),
            });
            app.manage(DataExchangeState {
                backend,
                data_dir: data_dir.clone(),
            });
            app.manage(watcher);
            app.manage(Arc::new(runtime));
            app.manage(Arc::new(ModelDownloadState::new(data_dir.clone())));
            app.manage(Arc::new(TagTranslationState::new(data_dir)));
            app.manage(NativeViewerState::default());
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            backend_request,
            restart_backend,
            inference_runtime_status,
            install_cuda_runtime,
            use_bundled_inference_runtime,
            create_uuid_v7,
            choose_collection_cover,
            restart_application,
            watch_directory,
            list_watched_directories,
            unwatch_directory,
            set_watched_directory_paused,
            sync_watched_directory_now,
            check_for_updates,
            storage_mode_info,
            trash_catalog_images,
            trash_delete::system_trash_available,
            export_catalog_data,
            import_catalog_data,
            preview_catalog_import,
            catalog_backup_create,
            catalog_backup_inspect,
            catalog_backup_restore,
            copy_image_to_clipboard,
            classify_dropped_paths,
            list_downloadable_models,
            download_model_package,
            cancel_model_download,
            native_preview_open,
            native_preview_theme,
            tag_translations_get_custom,
            tag_translations_import_custom,
            tag_translations_reset_custom,
            tag_translations_set_language
        ])
        .run(context)
        .expect("error while running ALICE desktop");
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        process::Command,
        sync::mpsc,
        thread,
        time::{Duration, Instant},
    };

    #[cfg(debug_assertions)]
    #[test]
    fn debug_cuda_runtime_requires_the_provider_and_accepts_root_or_lib() {
        let root = tempfile::tempdir().expect("temporary runtime root should exist");
        let lib = root.path().join("lib");
        std::fs::create_dir(&lib).expect("runtime lib should be created");
        std::fs::write(lib.join("onnxruntime.dll"), b"cpu").expect("runtime should be written");
        assert!(debug_cuda_runtime_library_dir_from_root(root.path()).is_none());
        std::fs::write(lib.join("onnxruntime_providers_cuda.dll"), b"cuda")
            .expect("CUDA provider should be written");
        assert_eq!(
            debug_cuda_runtime_library_dir_from_root(root.path()).as_deref(),
            Some(lib.as_path())
        );
        assert_eq!(
            debug_cuda_runtime_library_dir_from_root(&lib).as_deref(),
            Some(lib.as_path())
        );
    }

    fn failing_backend(diagnostic: Option<&str>) -> (BackendProcess, mpsc::Receiver<BackendEvent>) {
        #[cfg(target_os = "windows")]
        let command = {
            let mut command =
                Command::new(std::env::var_os("ComSpec").unwrap_or_else(|| "cmd.exe".into()));
            command.args(["/d", "/c"]);
            command.arg(match diagnostic {
                Some(message) => format!("echo {message} 1>&2 & exit /b 9"),
                None => "exit /b 9".into(),
            });
            command
        };
        #[cfg(not(target_os = "windows"))]
        let command = {
            let mut command = Command::new("sh");
            command.args([
                "-c",
                "[ -z \"$1\" ] || printf '%s\\n' \"$1\" >&2; exit 9",
                "backend-fixture",
                diagnostic.unwrap_or(""),
            ]);
            command
        };
        // This helper only starts a short-lived process; it never opens a catalog.
        let (sender, receiver) = mpsc::channel();
        let backend = BackendProcess::spawn(command, move |event| {
            let _ = sender.send(event);
        })
        .expect("fixture backend should spawn");
        (backend, receiver)
    }

    #[test]
    fn backend_startup_failure_preserves_stderr_for_current_and_later_requests() {
        let diagnostic = "alice-gallery: catalog migration checksum does not match";
        let (backend, events) = failing_backend(Some(diagnostic));
        let first_error = backend.request("health", Map::new()).unwrap_err();
        assert!(first_error.contains(diagnostic), "{first_error}");
        let event = events
            .recv_timeout(Duration::from_secs(5))
            .expect("failure event should arrive");
        assert_eq!(event.event, "backend.unavailable");
        assert_eq!(
            event.data.get("message").and_then(Value::as_str),
            Some(first_error.as_str())
        );
        assert_eq!(
            backend.request("health", Map::new()).unwrap_err(),
            first_error
        );
        assert!(backend.requests.lock().unwrap().pending.is_empty());
    }

    #[test]
    fn backend_exit_before_request_is_reported_without_writing_to_closed_pipe() {
        let (backend, events) = failing_backend(None);
        let event = events
            .recv_timeout(Duration::from_secs(5))
            .expect("failure event should arrive");
        let error = backend.request("health", Map::new()).unwrap_err();
        assert!(error.contains("local backend exited"), "{error}");
        assert_eq!(
            event.data.get("message").and_then(Value::as_str),
            Some(error.as_str())
        );
        assert!(backend.requests.lock().unwrap().pending.is_empty());
    }

    #[test]
    fn backend_stop_wakes_a_request_waiting_for_a_response() {
        let command = {
            #[cfg(target_os = "windows")]
            let mut command = Command::new("cmd.exe");
            #[cfg(target_os = "windows")]
            command.args(["/D", "/Q", "/C", "set /p frame= & set /p next="]);
            #[cfg(not(target_os = "windows"))]
            let mut command = Command::new("sh");
            #[cfg(not(target_os = "windows"))]
            command.args(["-c", "read frame; read next"]);
            command
        };
        let backend = Arc::new(BackendProcess::spawn(command, |_| {}).unwrap());
        let waiting_backend = Arc::clone(&backend);
        let waiting = thread::spawn(move || waiting_backend.request("health", Map::new()));
        let deadline = Instant::now() + Duration::from_secs(5);
        while backend.requests.lock().unwrap().pending.is_empty() {
            assert!(Instant::now() < deadline, "request was never registered");
            thread::yield_now();
        }
        backend.stop();
        assert!(waiting.join().unwrap().is_err());
        assert!(backend.requests.lock().unwrap().pending.is_empty());
    }

    #[test]
    fn watched_directory_config_filters_invalid_and_duplicate_entries() {
        let absolute = std::env::temp_dir().join("alice-watch-test");
        let collection_id = uuid::Uuid::now_v7().to_string();
        let bytes = serde_json::to_vec(&serde_json::json!([
            {"path": absolute, "collectionId": collection_id},
            {"path": absolute, "collectionId": null},
            {"path": "relative/path", "collectionId": null},
            {"path": std::env::temp_dir().join("alice-watch-invalid"), "collectionId": "invalid"}
        ]))
        .expect("watch config should encode");
        let parsed = parse_watched_directories(&bytes);
        assert_eq!(parsed.len(), 1);
        assert_eq!(
            parsed[0].collection_id.as_deref(),
            Some(collection_id.as_str())
        );
        assert!(parse_watched_directories(b"not json").is_empty());
    }

    #[test]
    fn tagger_asset_route_parses_originals_and_thumbnails_strictly() {
        let id = uuid::Uuid::now_v7().to_string();
        assert_eq!(
            parse_tagger_asset_route(&format!("/{id}")),
            Ok(TaggerAssetRoute::Original {
                image_id: id.clone()
            })
        );
        assert_eq!(
            parse_tagger_asset_route(&format!("/thumbnail/balanced/{id}")),
            Ok(TaggerAssetRoute::Thumbnail {
                profile: "balanced".to_string(),
                image_id: id.clone()
            })
        );
        assert_eq!(
            parse_tagger_asset_route(&format!("/thumbnail%2Fquality%2F{id}")),
            Ok(TaggerAssetRoute::Thumbnail {
                profile: "quality".to_string(),
                image_id: id.clone()
            })
        );
        assert!(parse_tagger_asset_route("/thumbnail/ultra/").is_err());
        assert!(parse_tagger_asset_route(&format!("/thumbnail/ultra/{id}")).is_err());
        assert!(parse_tagger_asset_route("/thumbnail/balanced/not-a-uuid").is_err());
        assert!(parse_tagger_asset_route("/../etc/passwd").is_err());
    }

    #[test]
    fn tauri_csp_allows_self_fetches_for_bundled_tag_dictionary() {
        let config: Value = serde_json::from_str(include_str!("../tauri.conf.json"))
            .expect("tauri.conf.json should be valid JSON");
        let csp = config["app"]["security"]["csp"]
            .as_str()
            .expect("app.security.csp should be configured");
        let connect_src = csp
            .split(';')
            .map(str::trim)
            .find(|directive| directive.starts_with("connect-src "))
            .expect("CSP should declare connect-src");
        let tokens: Vec<&str> = connect_src.split_whitespace().collect();
        assert!(
            tokens.contains(&"'self'"),
            "connect-src must allow 'self' so fetch('/tag-translations-zh.json') works in packaged WebView: {connect_src}"
        );
        assert!(tokens.contains(&"ipc:"));
        assert!(tokens.contains(&"http://ipc.localhost"));
    }

    #[test]
    fn resolve_data_dir_supports_portable_env_marker_directory_and_standard() {
        let root = tempfile::tempdir().expect("tempdir");
        let exe_dir = root.path().join("bin");
        std::fs::create_dir_all(&exe_dir).expect("exe dir");
        let exe = exe_dir.join("alice-desktop");
        let standard = root.path().join("standard-data");

        // 1. Standard mode by default
        let (dir, info) = resolve_data_dir(&exe, standard.clone(), None);
        assert_eq!(dir, standard);
        assert!(!info.portable);
        assert_eq!(info.reason, "standard");

        // 2. ALICE_PORTABLE_DIR env override
        let env_dir = root.path().join("custom-portable");
        let (dir, info) = resolve_data_dir(
            &exe,
            standard.clone(),
            Some(env_dir.as_os_str().to_os_string()),
        );
        assert_eq!(dir, env_dir);
        assert!(info.portable);
        assert_eq!(info.reason, "env");

        // 3. Adjacent portable.flag marker file
        let marker = exe_dir.join("portable.flag");
        std::fs::write(&marker, b"").expect("marker");
        let (dir, info) = resolve_data_dir(&exe, standard.clone(), None);
        assert_eq!(dir, exe_dir.join("alice-data"));
        assert!(info.portable);
        assert_eq!(info.reason, "marker");
        std::fs::remove_file(&marker).expect("remove marker");

        // 4. Existing adjacent alice-data directory
        let portable_data = exe_dir.join("alice-data");
        std::fs::create_dir_all(&portable_data).expect("alice-data");
        let (dir, info) = resolve_data_dir(&exe, standard.clone(), None);
        assert_eq!(dir, portable_data);
        assert!(info.portable);
        assert_eq!(info.reason, "directory");
    }

    #[test]
    fn tag_translation_commands_match_managed_arc_state() {
        let _: fn(
            State<'_, Arc<TagTranslationState>>,
        ) -> tag_translations::CustomTagDictionaryPayload = tag_translations_get_custom;
        let _: fn(
            State<'_, Arc<TagTranslationState>>,
            PathBuf,
        ) -> Result<tag_translations::CustomTagDictionaryPayload, String> =
            tag_translations_import_custom;
        let _: fn(
            State<'_, Arc<TagTranslationState>>,
        ) -> Result<tag_translations::CustomTagDictionaryPayload, String> =
            tag_translations_reset_custom;
        let _: fn(State<'_, Arc<TagTranslationState>>, String) -> Result<(), String> =
            tag_translations_set_language;
    }
}
