use std::{
    fs::File,
    io::Read,
    path::{Path, PathBuf},
    process::{Child, Command, Stdio},
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Mutex,
    },
    thread,
    time::{Duration, Instant},
};

use serde::Serialize;
use sha2::{Digest, Sha256};
use tauri::{AppHandle, Emitter, State};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum MirrorSource {
    HuggingFace,
    ModelScope,
}

impl MirrorSource {
    pub(crate) fn parse(raw: &str) -> Result<Self, String> {
        match raw.trim().to_ascii_lowercase().as_str() {
            "huggingface" | "hf" => Ok(Self::HuggingFace),
            "modelscope" | "ms" => Ok(Self::ModelScope),
            other => Err(format!("unsupported model mirror source: {other}")),
        }
    }

    pub(crate) fn as_str(self) -> &'static str {
        match self {
            Self::HuggingFace => "huggingface",
            Self::ModelScope => "modelscope",
        }
    }
}

#[derive(Debug, Clone)]
pub(crate) struct CatalogModelFileSpec {
    pub(crate) relative_path: &'static str,
    pub(crate) min_bytes: u64,
    pub(crate) expected_sha256: Option<&'static str>,
}

#[derive(Debug, Clone)]
pub(crate) struct CatalogModelSpec {
    pub(crate) id: &'static str,
    pub(crate) display_name: &'static str,
    pub(crate) kind: &'static str,
    pub(crate) semantic_preset: Option<&'static str>,
    pub(crate) hf_repo: &'static str,
    pub(crate) ms_repo: &'static str,
    pub(crate) files: &'static [CatalogModelFileSpec],
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct DownloadableModelInfo {
    pub(crate) id: String,
    pub(crate) display_name: String,
    pub(crate) kind: String,
    pub(crate) semantic_preset: Option<String>,
    pub(crate) hf_repo: String,
    pub(crate) ms_repo: String,
    pub(crate) files: Vec<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct DownloadedFileRecord {
    pub(crate) relative_path: String,
    pub(crate) size_bytes: u64,
    pub(crate) sha256: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct ModelDownloadResult {
    pub(crate) model_id: String,
    pub(crate) kind: String,
    pub(crate) semantic_preset: Option<String>,
    pub(crate) source: String,
    pub(crate) directory: String,
    pub(crate) files: Vec<DownloadedFileRecord>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
struct ModelDownloadProgressEvent {
    model_id: String,
    source: String,
    file_index: usize,
    file_count: usize,
    current_file: String,
    file_bytes: u64,
    phase: String,
}

const WD_EVA02_FILES: &[CatalogModelFileSpec] = &[
    CatalogModelFileSpec {
        relative_path: "selected_tags.csv",
        min_bytes: 1024,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "model.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
];

const SIGLIP2_BASE_FILES: &[CatalogModelFileSpec] = &[
    CatalogModelFileSpec {
        relative_path: "config.json",
        min_bytes: 64,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "tokenizer.json",
        min_bytes: 1024,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "onnx/vision_model.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "onnx/text_model.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
];

const SIGLIP2_SO400M_FILES: &[CatalogModelFileSpec] = &[
    CatalogModelFileSpec {
        relative_path: "config.json",
        min_bytes: 64,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "tokenizer.json",
        min_bytes: 1024,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "onnx/vision_model.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "onnx/text_model_int8.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
];

const CLIP_BASE_FILES: &[CatalogModelFileSpec] = &[
    CatalogModelFileSpec {
        relative_path: "config.json",
        min_bytes: 64,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "tokenizer.json",
        min_bytes: 1024,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "onnx/vision_model.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
    CatalogModelFileSpec {
        relative_path: "onnx/text_model.onnx",
        min_bytes: 1_000_000,
        expected_sha256: None,
    },
];

pub(crate) const MODEL_CATALOG: &[CatalogModelSpec] = &[
    CatalogModelSpec {
        id: "wd-eva02-large-tagger-v3",
        display_name: "WD EVA02 Large v3",
        kind: "tagger",
        semantic_preset: None,
        hf_repo: "SmilingWolf/wd-eva02-large-tagger-v3",
        ms_repo: "fireicewolf/wd-eva02-large-tagger-v3",
        files: WD_EVA02_FILES,
    },
    CatalogModelSpec {
        id: "siglip2-base-patch16-256",
        display_name: "SigLIP 2 Base 256",
        kind: "semantic",
        semantic_preset: Some("siglip2"),
        hf_repo: "onnx-community/siglip2-base-patch16-256-ONNX",
        ms_repo: "onnx-community/siglip2-base-patch16-256-ONNX",
        files: SIGLIP2_BASE_FILES,
    },
    CatalogModelSpec {
        id: "siglip2-base-patch16-224",
        display_name: "SigLIP 2 Base 224",
        kind: "semantic",
        semantic_preset: Some("siglip2"),
        hf_repo: "onnx-community/siglip2-base-patch16-224-ONNX",
        ms_repo: "onnx-community/siglip2-base-patch16-224-ONNX",
        files: SIGLIP2_BASE_FILES,
    },
    CatalogModelSpec {
        id: "siglip2-so400m-patch14-384",
        display_name: "SigLIP 2 So400m 384",
        kind: "semantic",
        semantic_preset: Some("siglip2"),
        hf_repo: "onnx-community/siglip2-so400m-patch14-384-ONNX",
        ms_repo: "onnx-community/siglip2-so400m-patch14-384-ONNX",
        files: SIGLIP2_SO400M_FILES,
    },
    CatalogModelSpec {
        id: "clip-vit-base-patch32",
        display_name: "CLIP ViT-B/32",
        kind: "semantic",
        semantic_preset: Some("clip"),
        hf_repo: "Xenova/clip-vit-base-patch32",
        ms_repo: "Xenova/clip-vit-base-patch32",
        files: CLIP_BASE_FILES,
    },
];

pub(crate) fn find_model_spec(id: &str) -> Option<&'static CatalogModelSpec> {
    MODEL_CATALOG.iter().find(|entry| entry.id == id)
}

pub(crate) fn build_file_download_url(
    spec: &CatalogModelSpec,
    source: MirrorSource,
    relative_path: &str,
) -> Result<String, String> {
    validate_relative_path(relative_path)?;
    let url = match source {
        MirrorSource::HuggingFace => {
            format!(
                "https://huggingface.co/{}/resolve/main/{}?download=true",
                spec.hf_repo, relative_path
            )
        }
        MirrorSource::ModelScope => {
            format!(
                "https://modelscope.cn/models/{}/resolve/master/{}",
                spec.ms_repo, relative_path
            )
        }
    };
    if !url.starts_with("https://huggingface.co/") && !url.starts_with("https://modelscope.cn/") {
        return Err("download URL violated allowed mirror host policy".into());
    }
    Ok(url)
}

pub(crate) fn validate_relative_path(relative_path: &str) -> Result<PathBuf, String> {
    if relative_path.is_empty() || relative_path.starts_with('/') || relative_path.contains('\\') {
        return Err(format!("unsafe model relative path: {relative_path}"));
    }
    let path = PathBuf::from(relative_path);
    for component in path.components() {
        match component {
            std::path::Component::Normal(_) => {}
            _ => return Err(format!("unsafe model relative path: {relative_path}")),
        }
    }
    Ok(path)
}

pub(crate) fn verify_downloaded_file(
    path: &Path,
    spec: &CatalogModelFileSpec,
) -> Result<(u64, String), String> {
    let meta = std::fs::metadata(path)
        .map_err(|error| format!("downloaded file is unreadable: {error}"))?;
    if !meta.is_file() {
        return Err("downloaded target is not a regular file".into());
    }
    let size = meta.len();
    if size < spec.min_bytes {
        return Err(format!(
            "downloaded file {} is unexpectedly small ({} bytes < {} bytes)",
            spec.relative_path, size, spec.min_bytes
        ));
    }
    if spec.relative_path.ends_with(".json") {
        let bytes = std::fs::read(path)
            .map_err(|error| format!("failed to read {}: {error}", spec.relative_path))?;
        serde_json::from_slice::<serde_json::Value>(&bytes).map_err(|error| {
            format!(
                "downloaded JSON {} is invalid (possible mirror HTML error page): {error}",
                spec.relative_path
            )
        })?;
    }
    let mut file = File::open(path)
        .map_err(|error| format!("failed to hash {}: {error}", spec.relative_path))?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 64 * 1024];
    loop {
        let read = file
            .read(&mut buf)
            .map_err(|error| format!("failed to read {}: {error}", spec.relative_path))?;
        if read == 0 {
            break;
        }
        hasher.update(&buf[..read]);
    }
    let digest = format!("{:x}", hasher.finalize());
    if let Some(expected) = spec.expected_sha256 {
        if !digest.eq_ignore_ascii_case(expected) {
            return Err(format!(
                "SHA-256 mismatch for {}: expected {expected}, got {digest}",
                spec.relative_path
            ));
        }
    }
    Ok((size, digest))
}

#[derive(Default)]
struct ActiveDownload {
    model_id: Option<String>,
    cancel_flag: Option<Arc<AtomicBool>>,
}

pub(crate) struct ModelDownloadState {
    data_dir: PathBuf,
    active: Mutex<ActiveDownload>,
}

impl ModelDownloadState {
    pub(crate) fn new(data_dir: PathBuf) -> Self {
        Self {
            data_dir,
            active: Mutex::new(ActiveDownload::default()),
        }
    }

    pub(crate) fn cancel(&self) -> bool {
        let Ok(guard) = self.active.lock() else {
            return false;
        };
        if let Some(flag) = guard.cancel_flag.as_ref() {
            flag.store(true, Ordering::SeqCst);
            return true;
        }
        false
    }
}

fn spawn_curl_download(url: &str, dest_part: &Path) -> Result<Child, String> {
    #[cfg(target_os = "windows")]
    let mut command = {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        let mut cmd = Command::new("curl.exe");
        cmd.creation_flags(CREATE_NO_WINDOW);
        cmd
    };
    #[cfg(not(target_os = "windows"))]
    let mut command = Command::new("curl");

    command
        .args([
            "--fail",
            "--location",
            "--retry",
            "3",
            "--retry-delay",
            "2",
            "--connect-timeout",
            "20",
            "--continue-at",
            "-",
            "--silent",
            "--show-error",
            "--user-agent",
            concat!("ALICE-Desktop/", env!("CARGO_PKG_VERSION")),
            "--output",
        ])
        .arg(dest_part)
        .arg(url)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|error| format!("failed to launch curl for model download: {error}"))
}

#[tauri::command]
pub(crate) fn list_downloadable_models() -> Vec<DownloadableModelInfo> {
    MODEL_CATALOG
        .iter()
        .map(|spec| DownloadableModelInfo {
            id: spec.id.to_string(),
            display_name: spec.display_name.to_string(),
            kind: spec.kind.to_string(),
            semantic_preset: spec.semantic_preset.map(str::to_string),
            hf_repo: spec.hf_repo.to_string(),
            ms_repo: spec.ms_repo.to_string(),
            files: spec
                .files
                .iter()
                .map(|file| file.relative_path.to_string())
                .collect(),
        })
        .collect()
}

#[tauri::command]
pub(crate) fn cancel_model_download(state: State<'_, Arc<ModelDownloadState>>) -> bool {
    state.cancel()
}

#[tauri::command]
pub(crate) async fn download_model_package(
    app: AppHandle,
    state: State<'_, Arc<ModelDownloadState>>,
    model_id: String,
    source: String,
) -> Result<ModelDownloadResult, String> {
    let spec =
        find_model_spec(&model_id).ok_or_else(|| format!("unknown model package: {model_id}"))?;
    let mirror = MirrorSource::parse(&source)?;
    let state = Arc::clone(state.inner());
    let cancel_flag = Arc::new(AtomicBool::new(false));
    {
        let mut active = state
            .active
            .lock()
            .map_err(|_| "model downloader state is unavailable")?;
        if let Some(current) = active.model_id.as_deref() {
            return Err(format!(
                "another model download ({current}) is already in progress"
            ));
        }
        active.model_id = Some(spec.id.to_string());
        active.cancel_flag = Some(Arc::clone(&cancel_flag));
    }

    struct ActiveGuard {
        state: Arc<ModelDownloadState>,
    }
    impl Drop for ActiveGuard {
        fn drop(&mut self) {
            if let Ok(mut active) = self.state.active.lock() {
                active.model_id = None;
                active.cancel_flag = None;
            }
        }
    }
    let guard = ActiveGuard {
        state: Arc::clone(&state),
    };

    tauri::async_runtime::spawn_blocking(move || {
        let _guard = guard;
        let target_dir = state.data_dir.join("model-downloads").join(spec.id);
        std::fs::create_dir_all(&target_dir)
            .map_err(|error| format!("failed to prepare download directory: {error}"))?;

        let mut downloaded_records = Vec::with_capacity(spec.files.len());
        let file_count = spec.files.len();

        for (index, file_spec) in spec.files.iter().enumerate() {
            if cancel_flag.load(Ordering::SeqCst) {
                return Err("model download cancelled".into());
            }
            let rel_path = validate_relative_path(file_spec.relative_path)?;
            let final_path = target_dir.join(&rel_path);
            if let Some(parent) = final_path.parent() {
                std::fs::create_dir_all(parent)
                    .map_err(|error| format!("failed to create model subdirectory: {error}"))?;
            }

            // If file already exists and passes verification, reuse it!
            if final_path.is_file() {
                if let Ok((size_bytes, sha256)) = verify_downloaded_file(&final_path, file_spec) {
                    let _ = app.emit(
                        "model.download.progress",
                        ModelDownloadProgressEvent {
                            model_id: spec.id.to_string(),
                            source: mirror.as_str().to_string(),
                            file_index: index + 1,
                            file_count,
                            current_file: file_spec.relative_path.to_string(),
                            file_bytes: size_bytes,
                            phase: "verified".into(),
                        },
                    );
                    downloaded_records.push(DownloadedFileRecord {
                        relative_path: file_spec.relative_path.to_string(),
                        size_bytes,
                        sha256,
                    });
                    continue;
                }
            }

            let part_path = final_path.with_file_name(format!(
                "{}.part",
                final_path
                    .file_name()
                    .and_then(|v| v.to_str())
                    .unwrap_or("file")
            ));
            let url = build_file_download_url(spec, mirror, file_spec.relative_path)?;
            let mut child = spawn_curl_download(&url, &part_path)?;
            let mut last_emit = Instant::now()
                .checked_sub(Duration::from_secs(1))
                .unwrap_or_else(Instant::now);

            loop {
                if cancel_flag.load(Ordering::SeqCst) {
                    let _ = child.kill();
                    let _ = child.wait();
                    return Err("model download cancelled".into());
                }
                match child.try_wait() {
                    Ok(Some(status)) => {
                        if !status.success() {
                            let mut err_text = String::new();
                            if let Some(mut stderr) = child.stderr.take() {
                                let _ = stderr.read_to_string(&mut err_text);
                            }
                            let detail = err_text.trim();
                            return Err(if detail.is_empty() {
                                format!(
                                    "failed to download {} (curl exit {:?})",
                                    file_spec.relative_path,
                                    status.code()
                                )
                            } else {
                                format!("failed to download {}: {detail}", file_spec.relative_path)
                            });
                        }
                        break;
                    }
                    Ok(None) => {
                        if last_emit.elapsed() >= Duration::from_millis(250) {
                            let file_bytes =
                                std::fs::metadata(&part_path).map(|m| m.len()).unwrap_or(0);
                            let _ = app.emit(
                                "model.download.progress",
                                ModelDownloadProgressEvent {
                                    model_id: spec.id.to_string(),
                                    source: mirror.as_str().to_string(),
                                    file_index: index + 1,
                                    file_count,
                                    current_file: file_spec.relative_path.to_string(),
                                    file_bytes,
                                    phase: "downloading".into(),
                                },
                            );
                            last_emit = Instant::now();
                        }
                        thread::sleep(Duration::from_millis(80));
                    }
                    Err(error) => {
                        let _ = child.kill();
                        return Err(format!("failed to monitor model download: {error}"));
                    }
                }
            }

            let _ = app.emit(
                "model.download.progress",
                ModelDownloadProgressEvent {
                    model_id: spec.id.to_string(),
                    source: mirror.as_str().to_string(),
                    file_index: index + 1,
                    file_count,
                    current_file: file_spec.relative_path.to_string(),
                    file_bytes: std::fs::metadata(&part_path).map(|m| m.len()).unwrap_or(0),
                    phase: "verifying".into(),
                },
            );

            let (size_bytes, sha256) = match verify_downloaded_file(&part_path, file_spec) {
                Ok(verified) => verified,
                Err(reason) => {
                    let _ = std::fs::remove_file(&part_path);
                    return Err(reason);
                }
            };
            if final_path.exists() {
                let _ = std::fs::remove_file(&final_path);
            }
            std::fs::rename(&part_path, &final_path).map_err(|error| {
                format!(
                    "failed to finalize downloaded file {}: {error}",
                    file_spec.relative_path
                )
            })?;
            downloaded_records.push(DownloadedFileRecord {
                relative_path: file_spec.relative_path.to_string(),
                size_bytes,
                sha256,
            });
        }

        let _ = app.emit(
            "model.download.progress",
            ModelDownloadProgressEvent {
                model_id: spec.id.to_string(),
                source: mirror.as_str().to_string(),
                file_index: file_count,
                file_count,
                current_file: String::new(),
                file_bytes: 0,
                phase: "completed".into(),
            },
        );

        Ok(ModelDownloadResult {
            model_id: spec.id.to_string(),
            kind: spec.kind.to_string(),
            semantic_preset: spec.semantic_preset.map(str::to_string),
            source: mirror.as_str().to_string(),
            directory: target_dir.to_string_lossy().into_owned(),
            files: downloaded_records,
        })
    })
    .await
    .map_err(|error| error.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn model_catalog_urls_enforce_allowed_mirrors_and_safe_paths() {
        for spec in MODEL_CATALOG {
            assert!(!spec.files.is_empty());
            for file in spec.files {
                let hf =
                    build_file_download_url(spec, MirrorSource::HuggingFace, file.relative_path)
                        .expect("hf url");
                assert!(hf.starts_with("https://huggingface.co/"));
                let ms =
                    build_file_download_url(spec, MirrorSource::ModelScope, file.relative_path)
                        .expect("ms url");
                assert!(ms.starts_with("https://modelscope.cn/"));
            }
        }
        assert!(validate_relative_path("../escape.onnx").is_err());
        assert!(validate_relative_path("/etc/passwd").is_err());
        assert!(validate_relative_path("onnx\\model.onnx").is_err());
        assert!(validate_relative_path("onnx/vision_model.onnx").is_ok());
    }

    #[test]
    fn verify_downloaded_file_checks_size_json_and_sha256() {
        let dir = tempfile::tempdir().expect("tempdir");
        let valid_json = dir.path().join("config.json");
        let content = br#"{"model_type":"siglip2","hidden_size":768,"image_size":256,"ok":true}"#;
        std::fs::write(&valid_json, content).unwrap();
        let expected_sha = format!("{:x}", Sha256::digest(content));

        let spec = CatalogModelFileSpec {
            relative_path: "config.json",
            min_bytes: 16,
            expected_sha256: Some(Box::leak(expected_sha.into_boxed_str())),
        };
        let (size, digest) = verify_downloaded_file(&valid_json, &spec).expect("valid json");
        assert_eq!(size, content.len() as u64);
        assert_eq!(digest.len(), 64);

        let html_error = dir.path().join("bad.json");
        std::fs::write(
            &html_error,
            b"<html><body>404 Not Found error page padding</body></html>",
        )
        .unwrap();
        let json_spec = CatalogModelFileSpec {
            relative_path: "config.json",
            min_bytes: 16,
            expected_sha256: None,
        };
        assert!(verify_downloaded_file(&html_error, &json_spec).is_err());

        let wrong_hash = CatalogModelFileSpec {
            relative_path: "config.json",
            min_bytes: 16,
            expected_sha256: Some(
                "0000000000000000000000000000000000000000000000000000000000000000",
            ),
        };
        assert!(verify_downloaded_file(&valid_json, &wrong_hash).is_err());
    }
}
