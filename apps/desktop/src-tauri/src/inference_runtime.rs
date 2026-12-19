use serde::{Deserialize, Serialize};
use std::{
    collections::BTreeSet,
    fs,
    path::{Path, PathBuf},
    sync::{Mutex, RwLock},
};

#[derive(Clone, Debug, Default, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct HostProbe {
    pub detected_gpu: Option<String>,
    pub driver_version: Option<String>,
    pub system_cuda_found: bool,
    pub system_cudnn_found: bool,
    pub discovered_runtime_dirs: Vec<PathBuf>,
}

#[derive(Clone, Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RuntimeStatus {
    platform: &'static str,
    supported: bool,
    configured: bool,
    active: bool,
    restart_required: bool,
    directory: Option<PathBuf>,
    error: Option<String>,
    host_probe: HostProbe,
}

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
struct Configuration {
    directory_name: String,
}

pub struct RuntimeState {
    data_dir: PathBuf,
    bundled_sidecar: PathBuf,
    #[cfg(target_os = "windows")]
    bundled_runtime: Option<PathBuf>,
    active_directory: RwLock<Option<PathBuf>>,
    startup_error: RwLock<Option<String>>,
    operation: Mutex<()>,
}

#[cfg(target_os = "windows")]
const CRT: [&str; 4] = [
    "msvcp140.dll",
    "msvcp140_1.dll",
    "vcruntime140.dll",
    "vcruntime140_1.dll",
];
#[cfg(not(target_os = "linux"))]
const REQUIRED: [&str; 7] = [
    "onnxruntime.dll",
    "onnxruntime_providers_shared.dll",
    "onnxruntime_providers_cuda.dll",
    "cudart64_12.dll",
    "cublas64_12.dll",
    "cublasLt64_12.dll",
    "cudnn64_9.dll",
];

#[cfg(target_os = "linux")]
const REQUIRED: [&str; 3] = [
    "libonnxruntime.so.1",
    "libonnxruntime_providers_shared.so",
    "libonnxruntime_providers_cuda.so",
];

fn supported() -> bool {
    cfg!(all(target_os = "linux", target_arch = "x86_64")) && !crate::running_in_flatpak()
}

impl RuntimeState {
    pub fn new(
        data_dir: PathBuf,
        bundled_sidecar: PathBuf,
        _bundled_runtime: Option<PathBuf>,
    ) -> Self {
        Self {
            data_dir,
            bundled_sidecar,
            #[cfg(target_os = "windows")]
            bundled_runtime: _bundled_runtime,
            active_directory: RwLock::new(None),
            startup_error: RwLock::new(None),
            operation: Mutex::new(()),
        }
    }

    pub fn active_directory(&self) -> Option<PathBuf> {
        self.active_directory
            .read()
            .unwrap_or_else(|e| e.into_inner())
            .clone()
    }

    fn startup_error(&self) -> Option<String> {
        self.startup_error
            .read()
            .unwrap_or_else(|e| e.into_inner())
            .clone()
    }

    fn config_path(&self) -> PathBuf {
        self.data_dir.join("inference-runtime.json")
    }
    fn root(&self) -> PathBuf {
        self.data_dir.join("inference-runtimes")
    }

    fn configured_directory(&self) -> Result<Option<PathBuf>, String> {
        if crate::running_in_flatpak() {
            return Ok(None);
        }
        let path = self.config_path();
        let bytes = match fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(None),
            Err(error) => return Err(format!("无法读取推理运行库配置：{error}")),
        };
        let config: Configuration = serde_json::from_slice(&bytes)
            .map_err(|error| format!("推理运行库配置损坏：{error}"))?;
        // Configuration can select only a directory published by this importer.
        let id = config
            .directory_name
            .strip_prefix("cuda-")
            .and_then(|id| uuid::Uuid::parse_str(id).ok())
            .ok_or("推理运行库目录标识无效")?;
        Ok(Some(self.root().join(format!("cuda-{id}"))))
    }

    pub fn prepare_startup(&self) {
        *self
            .active_directory
            .write()
            .unwrap_or_else(|e| e.into_inner()) = None;
        *self
            .startup_error
            .write()
            .unwrap_or_else(|e| e.into_inner()) = None;
        if !supported() {
            return;
        }
        match self.configured_directory().and_then(|directory| {
            if let Some(path) = &directory {
                validate_directory(path)?;
                self.stage_sidecar(path)?;
                // Linux CUDA/cuDNN may be supplied by the system and change
                // independently of the imported ORT. Fall back if they stop loading.
                #[cfg(target_os = "linux")]
                probe_cuda(&self.bundled_sidecar, path)?;
            }
            Ok(directory)
        }) {
            Ok(directory) => {
                *self
                    .active_directory
                    .write()
                    .unwrap_or_else(|e| e.into_inner()) = directory;
            }
            Err(error) => {
                *self
                    .startup_error
                    .write()
                    .unwrap_or_else(|e| e.into_inner()) =
                    Some(format!("CUDA 组件未能加载，当前使用随包运行库：{error}"));
            }
        }
        let _ = self.cleanup_unused_runtimes();
    }

    pub fn cleanup_unused_runtimes(&self) -> usize {
        let root = self.root();
        let Ok(entries) = fs::read_dir(&root) else {
            return 0;
        };
        let active = self.active_directory();
        let configured = self.configured_directory().ok().flatten();
        let mut removed = 0usize;
        for entry in entries.flatten() {
            let path = entry.path();
            let Some(name) = path.file_name().and_then(|value| value.to_str()) else {
                continue;
            };
            if !name.starts_with("cuda-") || !path.is_dir() {
                continue;
            }
            if active.as_ref() == Some(&path) || configured.as_ref() == Some(&path) {
                continue;
            }
            if fs::remove_dir_all(&path).is_ok() {
                removed += 1;
            }
        }
        removed
    }

    pub fn sidecar(&self) -> PathBuf {
        #[cfg(target_os = "windows")]
        {
            self.active_directory()
                .map(|path| path.join("alice-gallery.exe"))
                .unwrap_or_else(|| self.bundled_sidecar.clone())
        }
        #[cfg(not(target_os = "windows"))]
        self.bundled_sidecar.clone()
    }

    pub fn status(&self) -> RuntimeStatus {
        let active_dir = self.active_directory();
        let startup_error = self.startup_error();
        let host_probe = if crate::running_in_flatpak() {
            HostProbe {
                detected_gpu: None,
                driver_version: None,
                system_cuda_found: false,
                system_cudnn_found: false,
                discovered_runtime_dirs: Vec::new(),
            }
        } else {
            probe_host_environment()
        };
        match self.configured_directory() {
            Ok(directory) => RuntimeStatus {
                platform: std::env::consts::OS,
                supported: supported(),
                configured: directory.is_some(),
                active: active_dir.is_some(),
                restart_required: directory != active_dir,
                directory,
                error: startup_error,
                host_probe,
            },
            Err(error) => RuntimeStatus {
                platform: std::env::consts::OS,
                supported: supported(),
                configured: false,
                active: active_dir.is_some(),
                restart_required: false,
                directory: None,
                error: Some(error),
                host_probe,
            },
        }
    }

    fn stage_sidecar(&self, _destination: &Path) -> Result<(), String> {
        #[cfg(target_os = "windows")]
        {
            let destination = _destination;
            copy_if_changed(
                &self.bundled_sidecar,
                &destination.join("alice-gallery.exe"),
            )?;
            if let Some(worker_source) = self
                .bundled_sidecar
                .parent()
                .map(|dir| dir.join("tagger_inference_worker.exe"))
                .filter(|path| path.is_file())
            {
                copy_if_changed(
                    &worker_source,
                    &destination.join("tagger_inference_worker.exe"),
                )?;
            }
            let runtime = self
                .bundled_runtime
                .as_deref()
                .unwrap_or_else(|| self.bundled_sidecar.parent().unwrap());
            for name in CRT {
                copy_if_changed(&runtime.join(name), &destination.join(name))?;
            }
        }
        Ok(())
    }

    pub fn install(&self, source: &Path) -> Result<RuntimeStatus, String> {
        if crate::running_in_flatpak() {
            return Err("Flatpak 版本仅支持随包提供的 CPU 推理运行库".into());
        }
        if !supported() {
            return Err(
                "组件导入目前仅支持 Linux x86_64（Windows 平台已内置 Windows ML 硬件加速）".into(),
            );
        }
        let _guard = self
            .operation
            .try_lock()
            .map_err(|_| "正在配置推理运行库，请稍候")?;
        fs::create_dir_all(self.root()).map_err(|error| error.to_string())?;
        let extracted_archive = if source.is_file() {
            Some(extract_runtime_archive(&self.root(), source)?)
        } else {
            None
        };
        let search_root = extracted_archive
            .as_ref()
            .map(|dir| dir.path())
            .unwrap_or(source);
        let source = find_runtime_directory(search_root, 3).ok_or(
            if cfg!(target_os = "linux") {
                "请选择 Linux x64 ONNX Runtime GPU 组件目录或压缩包（.zip / .tar.gz / .tgz），需包含 libonnxruntime.so.1、libonnxruntime_providers_shared.so 和 libonnxruntime_providers_cuda.so"
            } else {
                "请选择完整的 CUDA 12 / cuDNN 9 / ONNX Runtime x64 组件目录或 .zip 压缩包"
            },
        )?;
        validate_directory(&source)?;
        let staging = tempfile::Builder::new()
            .prefix(".staging-")
            .tempdir_in(self.root())
            .map_err(|error| error.to_string())?;
        let mut count = 0;
        let mut bytes = 0u64;
        for entry in fs::read_dir(&source).map_err(|error| error.to_string())? {
            let entry = entry.map_err(|error| error.to_string())?;
            let path = entry.path();
            if !is_runtime_library(&entry.file_name().to_string_lossy()) {
                continue;
            }
            let file = library_source(&source, &path)?;
            let metadata = fs::metadata(&file).map_err(|error| error.to_string())?;
            count += 1;
            bytes += metadata.len();
            let limit = if cfg!(target_os = "linux") { 128 } else { 64 };
            if count > limit || bytes > 6 * 1024 * 1024 * 1024 {
                return Err(format!("组件目录超过 {limit} 个运行库或 6 GiB 限制"));
            }
            fs::copy(&file, staging.path().join(entry.file_name()))
                .map_err(|error| error.to_string())?;
        }
        self.stage_sidecar(staging.path())?;
        // Revalidate materialized files before loading any of the selected code.
        validate_directory(staging.path())?;
        probe_cuda(&self.bundled_sidecar, staging.path())?;
        let directory_name = format!("cuda-{}", uuid::Uuid::now_v7());
        let destination = self.root().join(&directory_name);
        fs::rename(staging.path(), &destination).map_err(|error| error.to_string())?;
        // Publish the configuration only after an isolated backend confirms CUDA.
        let result = self.save_configuration(&Configuration { directory_name });
        if result.is_err() {
            let _ = fs::remove_dir_all(&destination);
        }
        result?;
        Ok(self.status())
    }

    fn save_configuration(&self, configuration: &Configuration) -> Result<(), String> {
        use std::io::Write;
        let mut file =
            tempfile::NamedTempFile::new_in(&self.data_dir).map_err(|error| error.to_string())?;
        serde_json::to_writer(&mut file, configuration).map_err(|error| error.to_string())?;
        file.flush().map_err(|error| error.to_string())?;
        file.as_file()
            .sync_all()
            .map_err(|error| error.to_string())?;
        file.persist(self.config_path())
            .map_err(|error| error.to_string())?;
        Ok(())
    }

    pub fn use_bundled(&self) -> Result<RuntimeStatus, String> {
        let _guard = self
            .operation
            .try_lock()
            .map_err(|_| "正在配置推理运行库，请稍候")?;
        match fs::remove_file(self.config_path()) {
            Ok(()) => {}
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
            Err(error) => return Err(error.to_string()),
        }
        // Keep previous immutable runtimes while the active backend uses one;
        // unused directories are reclaimed on startup / hot-restart.
        Ok(self.status())
    }
}

fn find_runtime_directory(root: &Path, depth: usize) -> Option<PathBuf> {
    for candidate in [root.join("lib"), root.to_path_buf()] {
        if REQUIRED.iter().all(|name| candidate.join(name).is_file()) {
            return Some(candidate);
        }
    }
    if depth == 0 {
        return None;
    }
    let Ok(entries) = fs::read_dir(root) else {
        return None;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        let Ok(meta) = fs::symlink_metadata(&path) else {
            continue;
        };
        if meta.is_dir() && !meta.file_type().is_symlink() {
            if let Some(found) = find_runtime_directory(&path, depth - 1) {
                return Some(found);
            }
        }
    }
    None
}

fn extract_runtime_archive(root: &Path, archive: &Path) -> Result<tempfile::TempDir, String> {
    let lower = archive
        .file_name()
        .and_then(|value| value.to_str())
        .map(|value| value.to_ascii_lowercase())
        .unwrap_or_default();
    let tempdir = tempfile::Builder::new()
        .prefix(".extract-")
        .tempdir_in(root)
        .map_err(|error| format!("无法创建临时解压目录：{error}"))?;
    if lower.ends_with(".zip") {
        let file = fs::File::open(archive).map_err(|error| format!("无法打开压缩包：{error}"))?;
        let mut zip =
            zip::ZipArchive::new(file).map_err(|error| format!("无效的 ZIP 压缩包：{error}"))?;
        let mut total_bytes = 0u64;
        if zip.len() > 4096 {
            return Err("压缩包条目过多（超过 4096 项）".into());
        }
        for index in 0..zip.len() {
            let mut entry = zip
                .by_index(index)
                .map_err(|error| format!("读取压缩包条目失败：{error}"))?;
            let Some(relative) = entry.enclosed_name() else {
                return Err("压缩包包含非法路径，已拒绝解压".into());
            };
            let output = tempdir.path().join(relative);
            if entry.is_dir() {
                fs::create_dir_all(&output).map_err(|error| error.to_string())?;
                continue;
            }
            if let Some(parent) = output.parent() {
                fs::create_dir_all(parent).map_err(|error| error.to_string())?;
            }
            total_bytes = total_bytes.saturating_add(entry.size());
            if total_bytes > 6 * 1024 * 1024 * 1024 {
                return Err("压缩包解压体积超过 6 GiB 限制".into());
            }
            let mut dest = fs::File::create(&output).map_err(|error| error.to_string())?;
            std::io::copy(&mut entry, &mut dest).map_err(|error| error.to_string())?;
        }
        return Ok(tempdir);
    }
    #[cfg(target_os = "linux")]
    if lower.ends_with(".tar.gz") || lower.ends_with(".tgz") {
        let status = std::process::Command::new("tar")
            .arg("-xzf")
            .arg(archive)
            .arg("-C")
            .arg(tempdir.path())
            .arg("--no-same-owner")
            .arg("--no-same-permissions")
            .status()
            .map_err(|error| format!("无法调用 tar 解压压缩包：{error}"))?;
        if !status.success() {
            return Err("解压 .tar.gz / .tgz 组件压缩包失败".into());
        }
        return Ok(tempdir);
    }
    Err("仅支持导入目录，或 .zip / .tar.gz / .tgz 格式的组件压缩包".into())
}

fn probe_nvidia_smi() -> (Option<String>, Option<String>) {
    let mut command = std::process::Command::new("nvidia-smi");
    command
        .args(["--query-gpu=name,driver_version", "--format=csv,noheader"])
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null());
    #[cfg(target_os = "windows")]
    crate::backend_process::hide_child_console(&mut command);
    let Ok(output) = command.output() else {
        return (None, None);
    };
    if !output.status.success() {
        return (None, None);
    }
    let stdout = String::from_utf8_lossy(&output.stdout);
    let Some(line) = stdout.lines().map(str::trim).find(|line| !line.is_empty()) else {
        return (None, None);
    };
    let mut parts = line.splitn(2, ',');
    let gpu = parts
        .next()
        .map(str::trim)
        .filter(|value| !value.is_empty())
        .map(ToOwned::to_owned);
    let driver = parts
        .next()
        .map(str::trim)
        .filter(|value| !value.is_empty())
        .map(ToOwned::to_owned);
    (gpu, driver)
}

fn discover_local_runtime_dirs() -> Vec<PathBuf> {
    if !supported() {
        return Vec::new();
    }
    let mut candidates = Vec::new();
    let collect_matching = |base: PathBuf, out: &mut Vec<PathBuf>| {
        let Ok(entries) = fs::read_dir(base) else {
            return;
        };
        let mut matched: Vec<PathBuf> = entries
            .flatten()
            .map(|entry| entry.path())
            .filter(|path| {
                path.file_name()
                    .map(|name| name.to_string_lossy().to_ascii_lowercase())
                    .is_some_and(|name| name.contains("onnxruntime"))
            })
            .collect();
        matched.sort();
        matched.reverse();
        out.extend(matched);
    };
    #[cfg(target_os = "linux")]
    {
        for variable in ["ONNXRUNTIME_ROOT_DIR", "ORT_ROOT", "TAGGER_LINUX_ORT_ROOT"] {
            if let Some(value) = std::env::var_os(variable).filter(|v| !v.is_empty()) {
                candidates.push(PathBuf::from(value));
            }
        }
        candidates.push(PathBuf::from("/opt/onnxruntime"));
        collect_matching(PathBuf::from("/opt"), &mut candidates);
        if let Some(home) = std::env::var_os("HOME").map(PathBuf::from) {
            for base in [
                home.join(".local/share/ALICE-deps"),
                home.join(".local/share/tagger/runtime"),
                home.join(".local/opt"),
                home.join(".local/share"),
            ] {
                collect_matching(base, &mut candidates);
            }
        }
    }
    #[cfg(target_os = "windows")]
    {
        for variable in [
            "ALICE_ONNX_RUNTIME_ROOT",
            "ONNXRUNTIME_ROOT_DIR",
            "ONNXRUNTIME_ROOT",
            "ORT_ROOT",
        ] {
            if let Some(value) = std::env::var_os(variable).filter(|v| !v.is_empty()) {
                candidates.push(PathBuf::from(value));
            }
        }
        if let Some(local_app_data) = std::env::var_os("LOCALAPPDATA").map(PathBuf::from) {
            collect_matching(local_app_data.join("ALICE-deps"), &mut candidates);
            collect_matching(local_app_data, &mut candidates);
        }
    }
    let mut seen = BTreeSet::new();
    let mut discovered = Vec::new();
    for candidate in candidates {
        if let Some(found) = find_runtime_directory(&candidate, 1) {
            let key = found.canonicalize().unwrap_or_else(|_| found.clone());
            if seen.insert(key) {
                discovered.push(candidate);
            }
        }
    }
    discovered
}

fn probe_host_environment() -> HostProbe {
    let (detected_gpu, driver_version) = probe_nvidia_smi();
    #[cfg(target_os = "linux")]
    let (system_cuda_found, system_cudnn_found) = {
        let cuda_paths = [
            "/usr/local/cuda/lib64/libcudart.so.13",
            "/usr/local/cuda/lib64/libcudart.so.12",
            "/usr/local/cuda/targets/x86_64-linux/lib/libcudart.so.13",
            "/usr/local/cuda/targets/x86_64-linux/lib/libcudart.so.12",
            "/usr/lib/x86_64-linux-gnu/libcudart.so.13",
            "/usr/lib/x86_64-linux-gnu/libcudart.so.12",
        ];
        let cudnn_paths = [
            "/usr/lib/x86_64-linux-gnu/libcudnn.so.9",
            "/usr/local/cuda/lib64/libcudnn.so.9",
            "/usr/local/cuda/targets/x86_64-linux/lib/libcudnn.so.9",
        ];
        (
            cuda_paths.iter().any(|path| Path::new(path).exists()),
            cudnn_paths.iter().any(|path| Path::new(path).exists()),
        )
    };
    #[cfg(target_os = "windows")]
    let (system_cuda_found, system_cudnn_found) = {
        let cuda_path = std::env::var_os("CUDA_PATH").map(PathBuf::from);
        let cuda_ok = cuda_path.as_ref().is_some_and(|root| {
            root.join("bin/cudart64_12.dll").is_file() || root.join("bin/cudart64_13.dll").is_file()
        });
        let cudnn_ok = cuda_path
            .as_ref()
            .is_some_and(|root| root.join("bin/cudnn64_9.dll").is_file());
        (cuda_ok, cudnn_ok)
    };
    #[cfg(not(any(target_os = "linux", target_os = "windows")))]
    let (system_cuda_found, system_cudnn_found) = (false, false);

    HostProbe {
        detected_gpu,
        driver_version,
        system_cuda_found,
        system_cudnn_found,
        discovered_runtime_dirs: discover_local_runtime_dirs(),
    }
}

fn is_runtime_library(name: &str) -> bool {
    if cfg!(target_os = "linux") {
        REQUIRED.contains(&name)
            || [
                "libcudart",
                "libcublas",
                "libcublasLt",
                "libcudnn",
                "libcufft",
                "libcurand",
                "libnvrtc",
                "libnvJitLink",
            ]
            .iter()
            .any(|prefix| name.starts_with(prefix) && name.contains(".so"))
    } else {
        Path::new(name)
            .extension()
            .is_some_and(|ext| ext.eq_ignore_ascii_case("dll"))
    }
}

fn library_source(directory: &Path, path: &Path) -> Result<PathBuf, String> {
    let metadata = fs::symlink_metadata(path).map_err(|error| error.to_string())?;
    if cfg!(target_os = "linux") {
        // SDK soname symlinks are common. Materialize only files inside the
        // selected directory; never retain links into a removable source tree.
        let root = directory
            .canonicalize()
            .map_err(|error| error.to_string())?;
        let resolved = path.canonicalize().map_err(|error| error.to_string())?;
        if !resolved.starts_with(root) || !resolved.is_file() {
            return Err(format!(
                "组件链接必须指向所选目录内的普通文件：{}",
                path.display()
            ));
        }
        Ok(resolved)
    } else if metadata.is_file() && !metadata.file_type().is_symlink() {
        Ok(path.to_path_buf())
    } else {
        Err(format!("组件必须是普通 DLL 文件：{}", path.display()))
    }
}

#[cfg(target_os = "linux")]
fn validate_directory(path: &Path) -> Result<(), String> {
    use std::io::Read;
    for name in REQUIRED {
        let file_path = library_source(path, &path.join(name))
            .map_err(|error| format!("组件缺少 {name} 或无法读取：{error}"))?;
        let mut header = [0u8; 20];
        fs::File::open(file_path)
            .and_then(|mut file| file.read_exact(&mut header))
            .map_err(|_| format!("{name} 不是有效的 Linux x64 运行库"))?;
        if &header[..4] != b"\x7fELF"
            || header[4..7] != [2, 1, 1]
            || header[16..20] != [3, 0, 62, 0]
        {
            return Err(format!("{name} 需要 Linux x64 ELF 共享库"));
        }
    }
    Ok(())
}

#[cfg(not(target_os = "linux"))]
fn validate_directory(path: &Path) -> Result<(), String> {
    use std::io::{Read, Seek, SeekFrom};
    for name in REQUIRED {
        let file_path = path.join(name);
        let mut file = fs::File::open(&file_path)
            .map_err(|error| format!("组件缺少 {name} 或无法读取：{error}"))?;
        let mut header = [0u8; 64];
        file.read_exact(&mut header)
            .map_err(|_| format!("{name} 不是有效的 Windows x64 DLL"))?;
        let offset = u32::from_le_bytes(header[60..64].try_into().unwrap());
        let mut pe = [0u8; 6];
        file.seek(SeekFrom::Start(offset.into()))
            .and_then(|_| file.read_exact(&mut pe))
            .map_err(|_| format!("{name} 的 PE 头无效"))?;
        if &header[..2] != b"MZ" || &pe[..4] != b"PE\0\0" || pe[4..6] != [0x64, 0x86] {
            return Err(format!("{name} 需要 Windows x64 版本"));
        }
    }
    Ok(())
}

#[cfg(target_os = "windows")]
fn copy_if_changed(source: &Path, destination: &Path) -> Result<(), String> {
    use sha2::{Digest, Sha256};
    use std::io::Read;
    fn digest(path: &Path) -> std::io::Result<Vec<u8>> {
        let mut file = fs::File::open(path)?;
        let mut hasher = Sha256::new();
        let mut buffer = [0u8; 65536];
        loop {
            let count = file.read(&mut buffer)?;
            if count == 0 {
                break;
            }
            hasher.update(&buffer[..count]);
        }
        Ok(hasher.finalize().to_vec())
    }
    let source_hash =
        digest(source).map_err(|error| format!("无法读取 {}：{error}", source.display()))?;
    if digest(destination).ok().as_ref() != Some(&source_hash) {
        // Publish an updated sidecar atomically; never truncate a file being executed.
        let mut file = tempfile::NamedTempFile::new_in(destination.parent().unwrap())
            .map_err(|error| error.to_string())?;
        std::io::copy(
            &mut fs::File::open(source).map_err(|error| error.to_string())?,
            &mut file,
        )
        .map_err(|error| error.to_string())?;
        file.persist(destination)
            .map_err(|error| error.to_string())?;
    }
    Ok(())
}

fn probe_cuda(_bundled_sidecar: &Path, directory: &Path) -> Result<(), String> {
    let data = tempfile::tempdir().map_err(|error| error.to_string())?;
    #[cfg(target_os = "windows")]
    let executable = directory.join("alice-gallery.exe");
    #[cfg(not(target_os = "windows"))]
    let executable = _bundled_sidecar.to_path_buf();
    let mut command = std::process::Command::new(executable);
    #[cfg(target_os = "linux")]
    command.env("LD_LIBRARY_PATH", directory);
    command
        .arg("--stdio")
        .arg("--database")
        .arg(data.path().join("probe.sqlite3"))
        .env("TAGGER_MODEL_ROOT", data.path().join("models"));
    let backend = super::BackendProcess::spawn(command, |_| {})?;
    let health = backend.request_with_timeout(
        "health",
        serde_json::Map::new(),
        Some(std::time::Duration::from_secs(45)),
    )?;
    let backends = health["inferenceBackends"]
        .as_array()
        .ok_or("组件未报告推理能力")?;
    if let Some(cuda) = backends.iter().find(|item| item["id"] == "onnxCuda") {
        if cuda["available"] == true {
            return Ok(());
        }
        return Err(format!(
            "CUDA 检查失败：{}",
            cuda["reason"].as_str().unwrap_or("未知错误")
        ));
    }
    Err("此运行库未提供 CUDA 后端".into())
}

#[cfg(test)]
#[path = "inference_runtime_tests.rs"]
mod tests;
