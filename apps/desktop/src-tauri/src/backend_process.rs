use crate::inference_runtime;
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
#[cfg(target_os = "windows")]
use std::os::windows::process::CommandExt;
use std::{
    collections::{BTreeSet, HashMap, VecDeque},
    io::{BufRead, BufReader, Write},
    path::{Path, PathBuf},
    process::{Child, ChildStdin, Command, Stdio},
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc, Arc, Condvar, Mutex, RwLock,
    },
    thread,
    time::{Duration, Instant},
};
use tauri::{AppHandle, Emitter, Manager};

pub(crate) const PROTOCOL_VERSION: u64 = 1;

#[cfg(target_os = "windows")]
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// Prevent console-subsystem helpers from flashing a console window on Windows.
///
/// Existing stdin/stdout/stderr pipes and the viewer's own GUI window remain
/// available; this flag only suppresses a separate Windows console.
#[cfg(target_os = "windows")]
pub(crate) fn hide_child_console(command: &mut Command) {
    command.creation_flags(CREATE_NO_WINDOW);
}

type PendingSender = mpsc::Sender<Result<ResponseFrame, String>>;

#[derive(Debug, Deserialize)]
pub(crate) struct ResponseError {
    code: String,
    message: String,
    retryable: bool,
}

#[derive(Debug, Deserialize)]
pub(crate) struct ResponseFrame {
    pub(crate) v: u64,
    id: String,
    ok: bool,
    result: Option<Value>,
    error: Option<ResponseError>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub(crate) struct BackendEvent {
    pub(crate) v: u64,
    pub(crate) event: String,
    pub(crate) data: Map<String, Value>,
}

pub(crate) struct BackendProcess {
    child: Arc<Mutex<Child>>,
    stdin: Mutex<Option<ChildStdin>>,
    intentional_stop: Arc<AtomicBool>,
    pub(crate) requests: Arc<Mutex<BackendRequests>>,
    diagnostics: Arc<(Mutex<BackendDiagnostics>, Condvar)>,
}

#[derive(Default)]
pub(crate) struct BackendRequests {
    pub(crate) pending: HashMap<String, PendingSender>,
    failure: Option<String>,
}

#[derive(Default)]
struct BackendDiagnostics {
    lines: VecDeque<String>,
    closed: bool,
}

impl BackendProcess {
    pub(crate) fn start(
        app: AppHandle,
        sidecar: &Path,
        database: &Path,
        runtime_library_dir: Option<&Path>,
    ) -> Result<Self, String> {
        let mut command = Command::new(sidecar);
        command.arg("--stdio").arg("--database").arg(database);
        #[cfg(target_os = "linux")]
        if let Some(directory) = runtime_library_dir {
            command.env("LD_LIBRARY_PATH", directory);
        }
        #[cfg(target_os = "windows")]
        if let Some(directory) = runtime_library_dir {
            let current_path = std::env::var_os("PATH");
            let paths = std::iter::once(directory.to_path_buf()).chain(
                current_path
                    .as_deref()
                    .map(std::env::split_paths)
                    .into_iter()
                    .flatten(),
            );
            command.env(
                "PATH",
                std::env::join_paths(paths)
                    .map_err(|error| format!("Windows runtime path is invalid: {error}"))?,
            );
        }
        Self::spawn(command, move |event| {
            let _ = app.emit("backend-event", event);
        })
    }

    pub(crate) fn spawn(
        mut command: Command,
        on_event: impl Fn(BackendEvent) + Send + 'static,
    ) -> Result<Self, String> {
        #[cfg(target_os = "windows")]
        hide_child_console(&mut command);
        let mut child = command
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .map_err(|error| format!("failed to start local backend: {error}"))?;
        let stdin = child
            .stdin
            .take()
            .ok_or("local backend stdin is unavailable")?;
        let stdout = child
            .stdout
            .take()
            .ok_or("local backend stdout is unavailable")?;
        let stderr = child
            .stderr
            .take()
            .ok_or("local backend stderr is unavailable")?;
        let child = Arc::new(Mutex::new(child));
        let intentional_stop = Arc::new(AtomicBool::new(false));
        let requests = Arc::new(Mutex::new(BackendRequests::default()));
        let diagnostics = Arc::new((Mutex::new(BackendDiagnostics::default()), Condvar::new()));
        let stderr_diagnostics = Arc::clone(&diagnostics);
        thread::Builder::new()
            .name("tagger-backend-stderr".into())
            .spawn(move || {
                for line in BufReader::new(stderr).lines() {
                    let Ok(line) = line else { break };
                    eprintln!("{line}");
                    if let Ok(mut diagnostics) = stderr_diagnostics.0.lock() {
                        // Keep diagnostics bounded even when inference emits many log lines.
                        diagnostics
                            .lines
                            .push_back(line.chars().take(2048).collect());
                        while diagnostics.lines.len() > 16 {
                            diagnostics.lines.pop_front();
                        }
                    }
                }
                if let Ok(mut diagnostics) = stderr_diagnostics.0.lock() {
                    diagnostics.closed = true;
                    stderr_diagnostics.1.notify_all();
                }
            })
            .map_err(|error| format!("failed to start backend stderr reader: {error}"))?;
        let reader_requests = Arc::clone(&requests);
        let reader_diagnostics = Arc::clone(&diagnostics);
        let reader_child = Arc::clone(&child);
        let reader_intentional_stop = Arc::clone(&intentional_stop);
        thread::Builder::new()
            .name("tagger-backend-reader".into())
            .spawn(move || {
                let mut stdout = BufReader::new(stdout);
                let fail = |reason: &str| {
                    let message =
                        fail_backend(&reader_requests, &reader_diagnostics, &reader_child, reason);
                    if !reader_intentional_stop.load(Ordering::SeqCst) {
                        on_event(BackendEvent {
                            v: PROTOCOL_VERSION,
                            event: "backend.unavailable".into(),
                            data: Map::from_iter([("message".into(), Value::String(message))]),
                        });
                    }
                };
                loop {
                    let mut line = String::new();
                    match stdout.read_line(&mut line) {
                        Ok(0) => {
                            fail("local backend exited before responding");
                            return;
                        }
                        Ok(_) => {}
                        Err(error) => {
                            fail(&format!("failed to read backend response: {error}"));
                            return;
                        }
                    }
                    let value: Value = match serde_json::from_str(&line) {
                        Ok(value) => value,
                        Err(_) => {
                            fail("local backend emitted an invalid protocol frame");
                            return;
                        }
                    };
                    if value.get("event").is_some() {
                        match serde_json::from_value::<BackendEvent>(value) {
                            Ok(event) if event.v == PROTOCOL_VERSION => {
                                on_event(event);
                            }
                            _ => {
                                fail("local backend emitted an invalid event frame");
                                return;
                            }
                        }
                        continue;
                    }
                    let response: ResponseFrame = match serde_json::from_value(value) {
                        Ok(response) => response,
                        Err(_) => {
                            fail("local backend emitted an invalid response frame");
                            return;
                        }
                    };
                    let sender = reader_requests
                        .lock()
                        .ok()
                        .and_then(|mut requests| requests.pending.remove(&response.id));
                    if let Some(sender) = sender {
                        let _ = sender.send(Ok(response));
                    }
                }
            })
            .map_err(|error| format!("failed to start backend reader: {error}"))?;
        Ok(Self {
            child,
            stdin: Mutex::new(Some(stdin)),
            intentional_stop,
            requests,
            diagnostics,
        })
    }

    pub(crate) fn request(
        &self,
        method: &str,
        params: Map<String, Value>,
    ) -> Result<Value, String> {
        self.request_with_timeout(method, params, None)
    }

    pub(crate) fn request_with_timeout(
        &self,
        method: &str,
        params: Map<String, Value>,
        timeout: Option<Duration>,
    ) -> Result<Value, String> {
        let id = uuid::Uuid::now_v7().to_string();
        let frame = json!({
            "v": PROTOCOL_VERSION,
            "id": id,
            "method": method,
            "params": params,
        });
        let mut encoded = serde_json::to_vec(&frame)
            .map_err(|error| format!("failed to encode backend request: {error}"))?;
        encoded.push(b'\n');
        let (sender, receiver) = mpsc::channel();
        {
            let mut requests = self
                .requests
                .lock()
                .map_err(|_| "local backend request registry is unavailable".to_string())?;
            if let Some(failure) = &requests.failure {
                return Err(failure.clone());
            }
            requests.pending.insert(id.clone(), sender);
        }
        let send_result = self
            .stdin
            .lock()
            .map_err(|_| "local backend input is unavailable".to_string())
            .and_then(|mut stdin_guard| {
                let stdin = stdin_guard
                    .as_mut()
                    .ok_or_else(|| "local backend stdin is closed".to_string())?;
                stdin
                    .write_all(&encoded)
                    .and_then(|_| stdin.flush())
                    .map_err(|error| format!("failed to send backend request: {error}"))
            });
        if let Err(error) = send_result {
            return Err(fail_backend(
                &self.requests,
                &self.diagnostics,
                &self.child,
                &error,
            ));
        }
        let response = match timeout {
            Some(timeout) => receiver
                .recv_timeout(timeout)
                .map_err(|error| format!("local backend response timed out or closed: {error}")),
            None => receiver
                .recv()
                .map_err(|_| "local backend response channel closed".to_string()),
        };
        if response.is_err() {
            if let Ok(mut requests) = self.requests.lock() {
                requests.pending.remove(&id);
            }
        }
        let response = response??;
        if response.v != PROTOCOL_VERSION || response.id != id {
            return Err("local backend response correlation failed".into());
        }
        if response.ok {
            return response
                .result
                .ok_or_else(|| "local backend omitted the result".into());
        }
        let error = response
            .error
            .ok_or_else(|| "local backend omitted error details".to_string())?;
        Err(format!(
            "{}: {} (retryable={})",
            error.code, error.message, error.retryable
        ))
    }
    pub(crate) fn verify_catalog_ready(&self, timeout: Duration) -> Result<(), String> {
        let health = self.request_with_timeout("health", Map::new(), Some(timeout))?;
        let status = health
            .get("status")
            .and_then(Value::as_str)
            .ok_or_else(|| "local backend health response missing status".to_string())?;
        if status != "ok" && status != "degraded" {
            return Err(format!("local backend reported unhealthy status: {status}"));
        }
        if !health
            .get("catalogSchemaVersion")
            .and_then(Value::as_i64)
            .is_some_and(|version| version >= 1)
        {
            return Err("local backend health response missing valid catalogSchemaVersion".into());
        }
        let collections =
            self.request_with_timeout("collections.list", Map::new(), Some(timeout))?;
        if !collections.get("collections").is_some_and(Value::is_array) {
            return Err("local backend collections.list probe returned invalid payload".into());
        }
        Ok(())
    }

    /// Close stdin so the local backend exits its dispatch loop, flushes SQLite
    /// WAL cleanly, and shuts down workers; falls back to force-kill after `timeout`.
    pub(crate) fn graceful_stop(&self, timeout: Duration) -> bool {
        self.intentional_stop.store(true, Ordering::SeqCst);
        if let Ok(mut stdin_guard) = self.stdin.lock() {
            drop(stdin_guard.take());
        }
        let deadline = Instant::now() + timeout;
        loop {
            if let Ok(mut child) = self.child.lock() {
                match child.try_wait() {
                    Ok(Some(_)) => return true,
                    Ok(None) => {}
                    Err(_) => break,
                }
            } else {
                break;
            }
            if Instant::now() >= deadline {
                break;
            }
            thread::sleep(Duration::from_millis(20));
        }
        self.stop();
        false
    }

    pub(crate) fn has_exited(&self) -> Result<bool, String> {
        self.child
            .lock()
            .map_err(|_| "local backend process lock is unavailable".to_string())?
            .try_wait()
            .map(|status| status.is_some())
            .map_err(|error| format!("failed to check local backend exit: {error}"))
    }

    pub(crate) fn stop(&self) {
        self.intentional_stop.store(true, Ordering::SeqCst);
        if let Ok(mut stdin_guard) = self.stdin.lock() {
            drop(stdin_guard.take());
        }
        if let Ok(mut child) = self.child.lock() {
            let _ = child.kill();
            let _ = child.wait();
        }
    }
}

impl Drop for BackendProcess {
    fn drop(&mut self) {
        self.stop();
    }
}

fn fail_backend(
    requests: &Mutex<BackendRequests>,
    diagnostics: &(Mutex<BackendDiagnostics>, Condvar),
    child: &Mutex<Child>,
    reason: &str,
) -> String {
    // stdout and stderr EOF can arrive in either order. Give stderr a bounded
    // chance to drain so a startup failure is not replaced by a broken-pipe error.
    let stderr = diagnostics
        .0
        .lock()
        .ok()
        .and_then(|state| {
            diagnostics
                .1
                .wait_timeout_while(state, Duration::from_millis(250), |state| !state.closed)
                .ok()
                .map(|(state, _)| state.lines.iter().cloned().collect::<Vec<_>>().join("\n"))
        })
        .unwrap_or_default();
    let status = child
        .lock()
        .ok()
        .and_then(|mut child| child.try_wait().ok().flatten());
    let mut message = match status {
        Some(status) => format!("local backend exited ({status})"),
        None => reason.to_string(),
    };
    if !stderr.is_empty() {
        message.push_str(":\n");
        message.push_str(&stderr);
    }
    if let Ok(mut requests) = requests.lock() {
        let failure = requests.failure.get_or_insert(message).clone();
        for (_, sender) in requests.pending.drain() {
            let _ = sender.send(Err(failure.clone()));
        }
        return failure;
    }
    message
}

#[derive(Clone)]
pub(crate) struct BackendHandle(Arc<RwLock<Arc<BackendProcess>>>);

impl BackendHandle {
    pub(crate) fn new(process: Arc<BackendProcess>) -> Self {
        Self(Arc::new(RwLock::new(process)))
    }

    pub(crate) fn current(&self) -> Arc<BackendProcess> {
        self.0
            .read()
            .unwrap_or_else(|error| error.into_inner())
            .clone()
    }

    pub(crate) fn swap(&self, next: Arc<BackendProcess>) -> Arc<BackendProcess> {
        let mut guard = self.0.write().unwrap_or_else(|error| error.into_inner());
        std::mem::replace(&mut *guard, next)
    }

    pub(crate) fn request(
        &self,
        method: &str,
        params: Map<String, Value>,
    ) -> Result<Value, String> {
        self.current().request(method, params)
    }

    pub(crate) fn graceful_stop(&self, timeout: Duration) -> bool {
        self.current().graceful_stop(timeout)
    }

    pub(crate) fn stop(&self) {
        self.current().stop();
    }
}

pub(crate) struct BackendState {
    pub(crate) handle: BackendHandle,
    pub(crate) data_dir: PathBuf,
    pub(crate) bundled_runtime: Option<PathBuf>,
    pub(crate) restart_lock: Arc<Mutex<()>>,
}

pub(crate) fn allowed_methods() -> BTreeSet<&'static str> {
    [
        "health",
        "inference.windowsMl.status",
        "inference.windowsMl.installProviders",
        "catalog.backup",
        "catalog.relinkPrefix",
        "embeddings.models.list",
        "embeddings.models.install",
        "embeddings.upsert",
        "embeddings.missing",
        "embeddings.deleteModel",
        "embeddings.search",
        "embeddings.clusters",
        "embeddings.index",
        "models.list",
        "models.install",
        "inference.create",
        "collections.create",
        "collections.rename",
        "collections.cover.set",
        "collections.delete",
        "collections.images.remove",
        "collections.images.add",
        "images.deleteOriginals",
        "images.removeFromIndex",
        "images.files.copy",
        "collections.list",
        "savedQueries.create",
        "savedQueries.list",
        "savedQueries.rename",
        "savedQueries.delete",
        "images.query",
        "images.summaries",
        "images.attributes.update",
        "images.availability.check",
        "images.importFiles",
        "directories.scan",
        "thumbnails.create",
        "thumbnails.fetch",
        "images.preview.fetch",
        "tags.search",
        "images.tags.get",
        "images.tags.batchGet",
        "images.tags.manual",
        "images.generationMetadata.get",
        "tags.sidecar.export",
        "tags.sidecar.import",
        "duplicates.create",
        "duplicates.similar",
        "duplicates.list",
        "duplicates.review",
        "duplicates.excludePair",
        "duplicates.detect",
        "jobs.list",
        "jobs.update",
    ]
    .into_iter()
    .collect()
}

pub(crate) fn hot_restart_sidecar(
    app: &AppHandle,
    backend_state: &BackendState,
    runtime: &inference_runtime::RuntimeState,
) -> Result<inference_runtime::RuntimeStatus, String> {
    let _restart_guard = backend_state
        .restart_lock
        .lock()
        .unwrap_or_else(|error| error.into_inner());
    // Gracefully stop current sidecar first so SQLite checkpoints WAL cleanly
    // and releases file locks, VRAM, and Windows DLL handles.
    backend_state.handle.graceful_stop(Duration::from_secs(5));
    runtime.prepare_startup();
    let runtime_library_dir = runtime
        .active_directory()
        .or_else(|| backend_state.bundled_runtime.clone());
    let next = Arc::new(BackendProcess::start(
        app.clone(),
        &runtime.sidecar(),
        &backend_state.data_dir.join("catalog.sqlite3"),
        runtime_library_dir.as_deref(),
    )?);
    let _previous = backend_state.handle.swap(next);
    let _ = app.emit(
        "backend-event",
        BackendEvent {
            v: PROTOCOL_VERSION,
            event: "backend.restarted".into(),
            data: Map::new(),
        },
    );
    Ok(runtime.status())
}

pub(crate) fn sidecar_path(executable: &Path) -> Result<PathBuf, String> {
    let directory = executable
        .parent()
        .ok_or_else(|| "application executable directory is unavailable".to_string())?;
    #[cfg(target_os = "windows")]
    let name = "alice-gallery.exe";
    #[cfg(not(target_os = "windows"))]
    let name = "alice-gallery";
    Ok(directory.join(name))
}

#[cfg(target_os = "linux")]
pub(crate) fn bundled_runtime_library_dir(app: &AppHandle) -> Option<PathBuf> {
    let directory = app.path().resource_dir().ok()?.join("runtime/lib");
    directory
        .join("libonnxruntime.so.1")
        .is_file()
        .then_some(directory)
}

#[cfg(target_os = "windows")]
pub(crate) fn bundled_runtime_library_dir(app: &AppHandle) -> Option<PathBuf> {
    // Development builds may opt into a CUDA-enabled ORT without changing the
    // checked-in CPU resources.  The sidecar loads the runtime from this
    // directory through PATH; release builds intentionally never consult the
    // environment and use only the runtime shipped with the application.
    #[cfg(debug_assertions)]
    if let Some(directory) = debug_cuda_runtime_library_dir() {
        return Some(directory);
    }
    let directory = app.path().resource_dir().ok()?;
    directory
        .join("onnxruntime.dll")
        .is_file()
        .then_some(directory)
}

#[cfg(all(debug_assertions, target_os = "windows"))]
pub(crate) fn debug_cuda_runtime_library_dir() -> Option<PathBuf> {
    for variable in ["ALICE_ONNX_RUNTIME_ROOT", "ONNXRUNTIME_ROOT", "ORT_ROOT"] {
        let Some(value) = std::env::var_os(variable) else {
            continue;
        };
        if let Some(directory) = debug_cuda_runtime_library_dir_from_root(&PathBuf::from(value)) {
            return Some(directory);
        }
    }
    None
}

#[cfg(any(all(debug_assertions, target_os = "windows"), test))]
pub(crate) fn debug_cuda_runtime_library_dir_from_root(root: &Path) -> Option<PathBuf> {
    // The documented value is an ORT root. Accepting a direct `lib`
    // directory as well makes the diagnostic path less surprising when a
    // user copies an already prepared runtime directory.
    for candidate in [root.join("lib"), root.to_path_buf()] {
        if candidate.join("onnxruntime.dll").is_file()
            && candidate.join("onnxruntime_providers_cuda.dll").is_file()
        {
            return Some(candidate);
        }
    }
    None
}

#[cfg(not(any(target_os = "linux", target_os = "windows")))]
pub(crate) fn bundled_runtime_library_dir(_app: &AppHandle) -> Option<PathBuf> {
    None
}
