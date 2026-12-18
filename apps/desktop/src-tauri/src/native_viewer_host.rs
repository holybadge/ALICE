#[cfg(target_os = "windows")]
use crate::backend_process::hide_child_console;
use crate::backend_process::{BackendHandle, BackendState};
use crate::native_viewer;
use crate::tag_translations::TagTranslationState;
use serde::Deserialize;
use serde_json::{Map, Value};
use std::{
    collections::HashMap,
    io::{BufRead, BufReader, Write},
    path::PathBuf,
    process::{Child, ChildStdin, Command, Stdio},
    sync::{mpsc, Arc, Mutex},
    thread,
    time::Duration,
};
use tauri::{AppHandle, Emitter, Manager, State};

pub(crate) struct NativeViewerProcess {
    child: Child,
    stdin: Arc<Mutex<ChildStdin>>,
}

impl Drop for NativeViewerProcess {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

#[derive(Default)]
pub(crate) struct NativeViewerState(pub(crate) Mutex<HashMap<String, NativeViewerProcess>>);

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct NativePreviewImageRequest {
    image_id: String,
    display_name: String,
    width: Option<u64>,
    height: Option<u64>,
    file_size: Option<u64>,
    created_at: Option<i64>,
    mime_type: Option<String>,
    modified_at: Option<i64>,
    imported_at: i64,
    availability: String,
    #[serde(default)]
    favorite: bool,
    #[serde(default)]
    rating: Option<i64>,
    preview_data_url: Option<String>,
    #[serde(default)]
    dominant_colors: Vec<native_viewer::ViewerDominantColor>,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct NativePreviewRequest {
    images: Vec<NativePreviewImageRequest>,
    active_image_id: String,
    viewer_id: Option<String>,
    ui_language: Option<String>,
    color_scheme: String,
    accent_palette: String,
}

pub(crate) fn parse_native_viewer_accent_palette(
    value: &str,
) -> Option<native_viewer::ViewerAccentPalette> {
    match value {
        "gold" => Some(native_viewer::ViewerAccentPalette::Gold),
        "red" => Some(native_viewer::ViewerAccentPalette::Red),
        "pink" => Some(native_viewer::ViewerAccentPalette::Pink),
        "blue" => Some(native_viewer::ViewerAccentPalette::Blue),
        "white" => Some(native_viewer::ViewerAccentPalette::White),
        "green" => Some(native_viewer::ViewerAccentPalette::Green),
        _ => None,
    }
}

fn startup_bounds(
    app: &AppHandle,
    image: Option<(u64, u64)>,
    info_visible: bool,
) -> Option<native_viewer::StartupBounds> {
    let window = app.get_webview_window("main")?;
    let monitor = window.current_monitor().ok()??;
    let area = monitor.work_area();
    native_viewer::StartupBounds::calculate(
        [area.position.x, area.position.y],
        [area.size.width, area.size.height],
        monitor.scale_factor(),
        image,
        info_visible,
    )
}

#[tauri::command]
pub(crate) fn native_preview_open(
    app: AppHandle,
    backend: State<'_, BackendState>,
    viewer: State<'_, NativeViewerState>,
    translations: State<'_, Arc<TagTranslationState>>,
    request: NativePreviewRequest,
) -> Result<String, String> {
    if request.images.is_empty() || request.images.len() > 10_000 {
        return Err("native preview queue must contain between 1 and 10000 images".into());
    }
    if !request
        .images
        .iter()
        .any(|image| image.image_id == request.active_image_id)
    {
        return Err("native preview active image is not in the queue".into());
    }
    if request
        .viewer_id
        .as_deref()
        .is_some_and(|value| uuid::Uuid::parse_str(value).is_err())
        || !matches!(request.color_scheme.as_str(), "light" | "dark")
        || parse_native_viewer_accent_palette(&request.accent_palette).is_none()
    {
        return Err("native preview contains invalid viewer settings".into());
    }
    let viewer_id = request
        .viewer_id
        .clone()
        .unwrap_or_else(|| uuid::Uuid::now_v7().to_string());
    let theme = if request.color_scheme == "light" {
        native_viewer::ViewerTheme::Light
    } else {
        native_viewer::ViewerTheme::Dark
    };
    let accent_palette = parse_native_viewer_accent_palette(&request.accent_palette)
        .expect("native viewer accent palette was validated");
    let mut images = Vec::with_capacity(request.images.len());
    let mut preview_bytes = 0usize;
    for image in request.images {
        preview_bytes = preview_bytes.saturating_add(
            image
                .preview_data_url
                .as_ref()
                .map_or(0, |value| value.len()),
        );
        if uuid::Uuid::parse_str(&image.image_id).is_err()
            || image.display_name.len() > 1_024
            || image.availability.len() > 64
            || image.dominant_colors.len() > 6
            || image.dominant_colors.iter().any(|color| {
                color.rgb > 0xFFFFFF
                    || !color.weight.is_finite()
                    || !(0.0..=1.0).contains(&color.weight)
            })
            || image
                .preview_data_url
                .as_ref()
                .is_some_and(|value| value.len() > 2 * 1024 * 1024)
            || preview_bytes > 32 * 1024 * 1024
        {
            return Err("native preview contains invalid image metadata".into());
        }
        images.push(native_viewer::ViewerImage {
            image_id: image.image_id,
            display_name: image.display_name,
            width: image.width,
            height: image.height,
            file_size: image.file_size,
            created_at: image.created_at,
            mime_type: image.mime_type,
            modified_at: image.modified_at,
            imported_at: image.imported_at,
            availability: image.availability,
            favorite: image.favorite,
            rating: image.rating.filter(|value| (1..=5).contains(value)),
            preview_data_url: image.preview_data_url,
            dominant_colors: image.dominant_colors,
            path: None,
            expected_file_size: None,
            pixel_format: None,
            collections: vec![],
            tags: vec![],
        });
    }
    let mut guard = viewer
        .0
        .lock()
        .map_err(|_| "native viewer registry is unavailable".to_string())?;
    guard.retain(|_, process| process.child.try_wait().ok().flatten().is_none());
    let should_start = !guard.contains_key(&viewer_id);
    let mut active = None;
    if should_start {
        let mut command = Command::new(std::env::current_exe().map_err(|error| error.to_string())?);
        #[cfg(target_os = "windows")]
        hide_child_console(&mut command);
        command.arg("--tagger-native-viewer");
        let dimensions = images
            .iter()
            .find(|image| image.image_id == request.active_image_id)
            .and_then(|image| image.width.zip(image.height));
        // Use the same snapshot for window sizing and the child's first frame.
        let info_visible = if let Ok(dir) = app.path().app_data_dir() {
            command.env(native_viewer::sidebar::DATA_DIR, &dir);
            native_viewer::sidebar::load(&dir)
        } else {
            command.env_remove(native_viewer::sidebar::DATA_DIR);
            true
        };
        command.env(
            native_viewer::UI_LANGUAGE,
            if request.ui_language.as_deref() == Some("en") {
                "en"
            } else {
                "zh-CN"
            },
        );
        command.env(
            native_viewer::sidebar::INFO_VISIBLE,
            info_visible.to_string(),
        );
        if let Some(bounds) = startup_bounds(&app, dimensions, info_visible) {
            command.args(bounds.arguments());
        }
        let mut child = command
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|error| format!("failed to start native viewer: {error}"))?;
        let stdin =
            Arc::new(Mutex::new(child.stdin.take().ok_or_else(|| {
                "native viewer input is unavailable".to_string()
            })?));
        let stdout = child
            .stdout
            .take()
            .ok_or_else(|| "native viewer readiness output is unavailable".to_string())?;
        let stderr = child
            .stderr
            .take()
            .ok_or_else(|| "native viewer diagnostics output is unavailable".to_string())?;
        thread::Builder::new()
            .name("tagger-native-viewer-diagnostics".into())
            .spawn(move || {
                let stderr = BufReader::new(stderr);
                let mut parent_stderr = std::io::stderr();

                for line in stderr.lines() {
                    let Ok(line) = line else { break };
                    let _ = writeln!(parent_stderr, "{line}");
                }
            })
            .map_err(|error| error.to_string())?;
        let (ready_sender, ready_receiver) = mpsc::channel();
        let reader_stdin = Arc::clone(&stdin);
        let reader_backend = backend.handle.clone();
        let reader_translations = Arc::clone(translations.inner());
        let reader_app = app.clone();
        let reader_viewer_id = viewer_id.clone();
        thread::Builder::new()
            .name("tagger-native-viewer-ready".into())
            .spawn(move || {
                let mut stdout = BufReader::new(stdout);
                let mut line = String::new();
                let result = stdout
                    .read_line(&mut line)
                    .map_err(|error| error.to_string())
                    .and_then(|count| {
                        if count > 0 && line.trim() == r#"{"ready":true}"# {
                            Ok(())
                        } else {
                            Err("native viewer exited before GPU readiness".to_string())
                        }
                    });
                let ready = result.is_ok();
                let _ = ready_sender.send(result);
                if !ready {
                    return;
                }
                loop {
                    line.clear();
                    match stdout.read_line(&mut line) {
                        Ok(0) | Err(_) => return,
                        Ok(_) => {}
                    }
                    let Ok(event) = serde_json::from_str::<Value>(&line) else {
                        continue;
                    };
                    match event.get("event").and_then(Value::as_str) {
                        Some("resolve") => {
                            let Some(image_id) = event.get("imageId").and_then(Value::as_str)
                            else {
                                continue;
                            };
                            match resolve_native_viewer_image(
                                &reader_backend,
                                &reader_translations,
                                image_id,
                            ) {
                                Ok(image) => {
                                    let _ = send_native_viewer_command(
                                        &reader_stdin,
                                        &native_viewer::ViewerCommand::Resolve { image },
                                    );
                                }
                                Err(error) => {
                                    eprintln!("native viewer resolve failed: {error}");
                                    let _ = send_native_viewer_command(
                                        &reader_stdin,
                                        &native_viewer::ViewerCommand::ResolveFailed {
                                            image_id: image_id.to_owned(),
                                        },
                                    );
                                }
                            }
                        }
                        Some("preview") => {
                            let Some(id) = event
                                .get("imageId")
                                .and_then(Value::as_str)
                                .filter(|id| uuid::Uuid::parse_str(id).is_ok())
                            else {
                                continue;
                            };
                            let _ = send_native_viewer_command(
                                &reader_stdin,
                                &native_viewer::ViewerCommand::Preview {
                                    image_id: id.to_owned(),
                                    data_url: cached_preview(&reader_backend, id),
                                },
                            );
                        }
                        Some("navigate") => {
                            let Some(image_id) = event.get("imageId").and_then(Value::as_str)
                            else {
                                continue;
                            };
                            let Some(direction) = event.get("direction").and_then(Value::as_i64)
                            else {
                                continue;
                            };
                            if uuid::Uuid::parse_str(image_id).is_ok()
                                && matches!(direction, -1 | 1)
                            {
                                let _ = reader_app.emit(
                                    "native-preview-navigate",
                                    serde_json::json!({
                                        "viewerId": reader_viewer_id,
                                        "imageId": image_id,
                                        "direction": direction,
                                    }),
                                );
                            }
                        }
                        Some("openCollection") => {
                            let Some(collection_id) =
                                event.get("collectionId").and_then(Value::as_str)
                            else {
                                continue;
                            };
                            if uuid::Uuid::parse_str(collection_id).is_ok() {
                                let _ = reader_app.emit(
                                    "native-preview-open-collection",
                                    serde_json::json!({
                                        "viewerId": reader_viewer_id,
                                        "collectionId": collection_id,
                                    }),
                                );
                            }
                        }
                        Some("updateAttributes") => {
                            let Some(image_id) = event.get("imageId").and_then(Value::as_str)
                            else {
                                continue;
                            };
                            let Some(favorite) = event.get("favorite").and_then(Value::as_bool)
                            else {
                                continue;
                            };
                            if uuid::Uuid::parse_str(image_id).is_err() {
                                continue;
                            }
                            let rating = event
                                .get("rating")
                                .and_then(Value::as_i64)
                                .filter(|value| (1..=5).contains(value));
                            let note = reader_backend
                                .request(
                                    "images.summaries",
                                    Map::from_iter([
                                        ("schemaVersion".into(), Value::from(1)),
                                        ("imageIds".into(), serde_json::json!([image_id])),
                                    ]),
                                )
                                .ok()
                                .and_then(|res| {
                                    res.get("items")
                                        .and_then(Value::as_array)
                                        .and_then(|items| items.first())
                                        .and_then(|item| item.get("note"))
                                        .and_then(Value::as_str)
                                        .map(str::to_string)
                                })
                                .unwrap_or_default();
                            let updated_at = std::time::SystemTime::now()
                                .duration_since(std::time::UNIX_EPOCH)
                                .map(|duration| duration.as_millis() as i64)
                                .unwrap_or(0);
                            let mut params = Map::new();
                            params.insert("schemaVersion".into(), Value::from(1));
                            params.insert("imageId".into(), Value::from(image_id));
                            params.insert("favorite".into(), Value::from(favorite));
                            params.insert(
                                "rating".into(),
                                rating.map(Value::from).unwrap_or(Value::Null),
                            );
                            params.insert("note".into(), Value::from(note.clone()));
                            params.insert("updatedAt".into(), Value::from(updated_at));
                            match reader_backend.request("images.attributes.update", params) {
                                Ok(_) => {
                                    let _ = reader_app.emit(
                                        "native-preview-attributes-updated",
                                        serde_json::json!({
                                            "viewerId": reader_viewer_id,
                                            "imageId": image_id,
                                            "favorite": favorite,
                                            "rating": rating,
                                            "note": note,
                                        }),
                                    );
                                }
                                Err(error) => {
                                    eprintln!("native viewer attribute update failed: {error}");
                                }
                            }
                        }
                        _ => {}
                    }
                }
            })
            .map_err(|error| error.to_string())?;
        // Resolve the active image while the child initializes wgpu. These are independent
        // cold-start costs, so overlapping them shortens the first visible frame.
        active = match resolve_native_viewer_image(
            &backend.handle,
            translations.inner(),
            &request.active_image_id,
        ) {
            Ok(image) => Some(image),
            Err(error) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(error);
            }
        };
        if let Some(resolved) = active.as_ref() {
            if let Some(image) = images
                .iter_mut()
                .find(|image| image.image_id == request.active_image_id)
            {
                image.path = Some(resolved.path.clone());
                image.expected_file_size = Some(resolved.expected_file_size);
                image.pixel_format = resolved.pixel_format.clone();
                image.collections = resolved.collections.clone();
                image.tags = resolved.tags.clone();
            }
        }
        let initial_command = native_viewer::ViewerCommand::Open {
            images: images.clone(),
            active_image_id: request.active_image_id.clone(),
            theme,
            accent_palette,
        };
        if let Err(error) = send_native_viewer_command(&stdin, &initial_command) {
            let _ = child.kill();
            let _ = child.wait();
            return Err(error);
        }
        match ready_receiver.recv_timeout(Duration::from_secs(8)) {
            Ok(Ok(())) => {}
            Ok(Err(error)) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err(error);
            }
            Err(_) => {
                let _ = child.kill();
                let _ = child.wait();
                return Err("native viewer GPU initialization timed out".into());
            }
        }
        guard.insert(viewer_id.clone(), NativeViewerProcess { child, stdin });
    }
    if should_start {
        return Ok(viewer_id);
    }
    let active = match active {
        Some(image) => image,
        None => resolve_native_viewer_image(
            &backend.handle,
            translations.inner(),
            &request.active_image_id,
        )?,
    };
    if let Some(image) = images
        .iter_mut()
        .find(|image| image.image_id == request.active_image_id)
    {
        image.path = Some(active.path);
        image.expected_file_size = Some(active.expected_file_size);
        image.pixel_format = active.pixel_format;
        image.collections = active.collections;
        image.tags = active.tags;
    }
    let command = native_viewer::ViewerCommand::Open {
        images,
        active_image_id: request.active_image_id,
        theme,
        accent_palette,
    };
    let process = guard
        .get_mut(&viewer_id)
        .ok_or_else(|| "native viewer failed to start".to_string())?;
    if let Err(error) = send_native_viewer_command(&process.stdin, &command) {
        guard.remove(&viewer_id);
        return Err(error);
    }
    Ok(viewer_id)
}

pub(crate) fn send_native_viewer_command(
    stdin: &Arc<Mutex<ChildStdin>>,
    command: &native_viewer::ViewerCommand,
) -> Result<(), String> {
    let mut stdin = stdin
        .lock()
        .map_err(|_| "native viewer input is unavailable".to_string())?;
    serde_json::to_writer(&mut *stdin, command).map_err(|error| error.to_string())?;
    stdin
        .write_all(b"\n")
        .and_then(|_| stdin.flush())
        .map_err(|error| format!("failed to send native preview command: {error}"))
}

#[tauri::command]
pub(crate) fn native_preview_theme(
    viewer: State<'_, NativeViewerState>,
    color_scheme: String,
    accent_palette: String,
) -> Result<(), String> {
    let theme = match color_scheme.as_str() {
        "light" => native_viewer::ViewerTheme::Light,
        "dark" => native_viewer::ViewerTheme::Dark,
        _ => return Err("native preview theme is invalid".into()),
    };
    let accent_palette = parse_native_viewer_accent_palette(&accent_palette)
        .ok_or_else(|| "native preview accent palette is invalid".to_string())?;
    let mut viewers = viewer
        .0
        .lock()
        .map_err(|_| "native viewer registry is unavailable".to_string())?;
    viewers.retain(|_, process| {
        if process.child.try_wait().ok().flatten().is_some() {
            return false;
        }
        send_native_viewer_command(
            &process.stdin,
            &native_viewer::ViewerCommand::Theme {
                theme,
                accent_palette,
            },
        )
        .is_ok()
    });
    Ok(())
}

// Native binary thumbnail URLs are only meaningful in the WebView. Read
// already cached variants by UUID; a miss must never start a generation job.
fn cached_preview(backend: &BackendHandle, id: &str) -> Option<String> {
    for profile in ["quality", "balanced", "economy"] {
        let params = Map::from_iter([
            ("schemaVersion".into(), Value::from(1)),
            ("imageIds".into(), serde_json::json!([id])),
            ("profile".into(), Value::from(profile)),
            ("encoding".into(), Value::from("base64")),
        ]);
        let response = backend.request("thumbnails.fetch", params).ok()?;
        let item = &response["items"][0];
        if item["ready"] != true || item["imageId"] != id {
            continue;
        }
        let mime = item["mimeType"].as_str()?;
        let data = item["base64"].as_str()?;
        if mime.starts_with("image/") && data.len() <= 2 * 1024 * 1024 {
            return Some(format!("data:{mime};base64,{data}"));
        }
    }
    None
}

pub(crate) fn resolve_native_viewer_image(
    backend: &BackendHandle,
    translations: &TagTranslationState,
    image_id: &str,
) -> Result<native_viewer::ViewerResolvedImage, String> {
    if uuid::Uuid::parse_str(image_id).is_err() {
        return Err("native preview requested an invalid image identity".into());
    }
    let mut params = Map::new();
    params.insert("schemaVersion".into(), Value::from(1));
    params.insert("imageId".into(), Value::from(image_id));
    let value = backend.request("images.original.resolve", params.clone())?;
    let path = value
        .get("path")
        .and_then(Value::as_str)
        .map(PathBuf::from)
        .ok_or_else(|| "local backend returned an invalid native preview path".to_string())?;
    let expected_file_size = value
        .get("fileSize")
        .and_then(Value::as_u64)
        .ok_or_else(|| "local backend returned an invalid native preview identity".to_string())?;
    let details = backend.request("images.tags.get", params).ok();
    let tags = details
        .as_ref()
        .and_then(|result| result.get("effectiveTags"))
        .and_then(Value::as_array)
        .cloned()
        .unwrap_or_default()
        .into_iter()
        .filter_map(|tag| {
            let raw_name = tag.get("name")?.as_str()?.to_string();
            let display_name = translations.format_display_name(&raw_name);
            Some(native_viewer::ViewerTag {
                name: raw_name,
                display_name,
                category: tag.get("category").and_then(Value::as_i64).unwrap_or(0),
                confidence: tag.get("confidence").and_then(Value::as_f64),
                source: tag
                    .get("source")
                    .and_then(Value::as_str)
                    .unwrap_or("unknown")
                    .to_string(),
            })
        })
        .collect();
    let pixel_format = details
        .as_ref()
        .and_then(|result| result.get("pixelFormat"))
        .and_then(Value::as_str)
        .map(str::to_string);
    let collections = details
        .as_ref()
        .and_then(|result| result.get("collections"))
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
        .filter_map(|collection| {
            let id = collection.get("id")?.as_str()?;
            if uuid::Uuid::parse_str(id).is_err() {
                return None;
            }
            Some(native_viewer::ViewerCollection {
                id: id.to_string(),
                name: collection.get("name")?.as_str()?.to_string(),
            })
        })
        .collect();
    Ok(native_viewer::ViewerResolvedImage {
        image_id: image_id.to_string(),
        path,
        expected_file_size,
        pixel_format,
        collections,
        tags,
    })
}
