use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{Arc, Condvar, Mutex},
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

use notify::{
    event::{AccessKind, AccessMode, MetadataKind, ModifyKind},
    EventKind, RecommendedWatcher, RecursiveMode, Watcher,
};
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};
use uuid::Uuid;

use crate::backend_process::BackendHandle;

pub(crate) const DEBOUNCE_QUIET_WINDOW: Duration = Duration::from_millis(1200);
pub(crate) const MAX_DEBOUNCE_WAIT: Duration = Duration::from_secs(8);
const MAX_WATCHED_DIRECTORIES: usize = 64;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct WatchedDirectory {
    pub(crate) path: PathBuf,
    pub(crate) collection_id: Option<String>,
    #[serde(default)]
    pub(crate) paused: bool,
}

#[derive(Debug, Clone, Default)]
struct DirectoryRuntimeInfo {
    last_synced_at: Option<u64>,
    last_error: Option<String>,
}

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct WatchedDirectoryStatus {
    pub(crate) path: String,
    pub(crate) collection_id: Option<String>,
    pub(crate) paused: bool,
    pub(crate) exists: bool,
    pub(crate) pending_sync: bool,
    pub(crate) last_synced_at: Option<u64>,
    pub(crate) last_error: Option<String>,
}

#[derive(Debug, Clone, Copy)]
struct PendingDirSync {
    first_dirty: Instant,
    last_dirty: Instant,
}

impl PendingDirSync {
    fn deadline(self) -> Instant {
        let quiet_deadline = self.last_dirty + DEBOUNCE_QUIET_WINDOW;
        let max_deadline = self.first_dirty + MAX_DEBOUNCE_WAIT;
        quiet_deadline.min(max_deadline)
    }
}

#[derive(Default)]
struct PendingSyncQueue {
    pending: HashMap<PathBuf, PendingDirSync>,
    shutdown: bool,
}

impl PendingSyncQueue {
    fn mark_dirty(&mut self, path: PathBuf, now: Instant) {
        self.pending
            .entry(path)
            .and_modify(|entry| entry.last_dirty = now)
            .or_insert(PendingDirSync {
                first_dirty: now,
                last_dirty: now,
            });
    }

    fn remove(&mut self, path: &Path) {
        self.pending.remove(path);
    }

    fn contains(&self, path: &Path) -> bool {
        self.pending.contains_key(path)
    }

    fn next_deadline(&self) -> Option<Instant> {
        self.pending.values().map(|entry| entry.deadline()).min()
    }

    fn take_due(&mut self, now: Instant) -> Vec<PathBuf> {
        let due: Vec<PathBuf> = self
            .pending
            .iter()
            .filter_map(|(path, entry)| (now >= entry.deadline()).then_some(path.clone()))
            .collect();
        for path in &due {
            self.pending.remove(path);
        }
        due
    }
}

#[derive(Clone)]
pub(crate) struct DirectoryWatchState {
    pub(crate) config_path: PathBuf,
    pub(crate) entries: Arc<Mutex<Vec<WatchedDirectory>>>,
    pub(crate) watcher: Arc<Mutex<RecommendedWatcher>>,
    backend: BackendHandle,
    queue: Arc<(Mutex<PendingSyncQueue>, Condvar)>,
    runtime: Arc<Mutex<HashMap<PathBuf, DirectoryRuntimeInfo>>>,
}

fn now_epoch_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_millis() as u64)
        .unwrap_or(0)
}

pub(crate) fn parse_watched_directories(bytes: &[u8]) -> Vec<WatchedDirectory> {
    let Ok(parsed) = serde_json::from_slice::<Vec<WatchedDirectory>>(bytes) else {
        return Vec::new();
    };
    let mut unique = Vec::new();
    for entry in parsed {
        if entry.path.is_absolute()
            && entry
                .collection_id
                .as_deref()
                .map(|id| Uuid::parse_str(id).is_ok())
                .unwrap_or(true)
            && !unique
                .iter()
                .any(|existing: &WatchedDirectory| existing.path == entry.path)
        {
            unique.push(entry);
            if unique.len() >= MAX_WATCHED_DIRECTORIES {
                break;
            }
        }
    }
    unique
}

fn persist_entries(config_path: &Path, entries: &[WatchedDirectory]) -> Result<(), String> {
    let bytes = serde_json::to_vec_pretty(entries)
        .map_err(|error| format!("failed to encode watched directories: {error}"))?;
    let tmp_path = config_path.with_extension("json.tmp");
    if std::fs::write(&tmp_path, &bytes).is_ok() && std::fs::rename(&tmp_path, config_path).is_ok()
    {
        return Ok(());
    }
    let _ = std::fs::remove_file(&tmp_path);
    std::fs::write(config_path, bytes)
        .map_err(|error| format!("failed to persist watched directories: {error}"))
}

fn trigger_directory_scan(
    request: impl FnOnce(&str, Map<String, Value>) -> Result<Value, String>,
    path: &Path,
    collection_id: Option<&str>,
    runtime: &Mutex<HashMap<PathBuf, DirectoryRuntimeInfo>>,
) -> Result<(), String> {
    let params = Map::from_iter([
        ("schemaVersion".into(), Value::from(1)),
        ("id".into(), Value::from(Uuid::now_v7().to_string())),
        ("root".into(), Value::from(path.to_string_lossy().as_ref())),
        ("collectionId".into(), Value::from(collection_id)),
        ("createdAt".into(), Value::from(now_epoch_ms())),
    ]);
    let result = request("directories.scan", params).map(|_| ());
    if let Ok(mut stats) = runtime.lock() {
        let info = stats.entry(path.to_path_buf()).or_default();
        match &result {
            Ok(()) => {
                info.last_synced_at = Some(now_epoch_ms());
                info.last_error = None;
            }
            Err(error) => {
                info.last_error = Some(error.clone());
            }
        }
    }
    result
}

fn affects_directory_catalog(kind: EventKind) -> bool {
    match kind {
        // A scan (and the gallery itself) opens files and directories to read
        // them. Treating those opens as changes makes each scan enqueue another.
        EventKind::Access(access) => matches!(access, AccessKind::Close(AccessMode::Write)),
        EventKind::Modify(ModifyKind::Metadata(MetadataKind::AccessTime)) => false,
        _ => true,
    }
}

impl DirectoryWatchState {
    pub(crate) fn start(config_path: PathBuf, backend: BackendHandle) -> Result<Self, String> {
        let initial_entries = std::fs::read(&config_path)
            .ok()
            .map(|bytes| parse_watched_directories(&bytes))
            .unwrap_or_default();
        let entries = Arc::new(Mutex::new(initial_entries.clone()));
        let queue = Arc::new((Mutex::new(PendingSyncQueue::default()), Condvar::new()));
        let runtime = Arc::new(Mutex::new(HashMap::<PathBuf, DirectoryRuntimeInfo>::new()));

        let watcher_entries = Arc::clone(&entries);
        let watcher_queue = Arc::clone(&queue);
        let mut watcher =
            notify::recommended_watcher(move |event: notify::Result<notify::Event>| {
                let Ok(event) = event else { return };
                if event.paths.is_empty() || !affects_directory_catalog(event.kind) {
                    return;
                }
                let matched_roots: Vec<PathBuf> = {
                    let Ok(guard) = watcher_entries.lock() else {
                        return;
                    };
                    guard
                        .iter()
                        .filter(|entry| {
                            !entry.paused
                                && event.paths.iter().any(|path| path.starts_with(&entry.path))
                        })
                        .map(|entry| entry.path.clone())
                        .collect()
                };
                if matched_roots.is_empty() {
                    return;
                }
                let now = Instant::now();
                let (lock, cv) = &*watcher_queue;
                if let Ok(mut pending) = lock.lock() {
                    for root in matched_roots {
                        pending.mark_dirty(root, now);
                    }
                    cv.notify_one();
                }
            })
            .map_err(|error| format!("failed to initialize directory watcher: {error}"))?;

        for entry in &initial_entries {
            if !entry.paused && entry.path.is_dir() {
                let _ = watcher.watch(&entry.path, RecursiveMode::Recursive);
            }
        }

        // Dedicated trailing-edge debounce scheduler thread.
        let worker_entries = Arc::clone(&entries);
        let worker_queue = Arc::clone(&queue);
        let worker_runtime = Arc::clone(&runtime);
        let worker_backend = backend.clone();
        thread::Builder::new()
            .name("tagger-directory-sync".into())
            .spawn(move || {
                let (lock, cv) = &*worker_queue;
                loop {
                    let due_paths = {
                        let Ok(mut guard) = lock.lock() else { break };
                        loop {
                            if guard.shutdown {
                                return;
                            }
                            let now = Instant::now();
                            let due = guard.take_due(now);
                            if !due.is_empty() {
                                break due;
                            }
                            if let Some(deadline) = guard.next_deadline() {
                                let wait = deadline.saturating_duration_since(now);
                                if wait.is_zero() {
                                    continue;
                                }
                                let Ok((next_guard, _)) = cv.wait_timeout(guard, wait) else {
                                    return;
                                };
                                guard = next_guard;
                            } else {
                                let Ok(next_guard) = cv.wait(guard) else {
                                    return;
                                };
                                guard = next_guard;
                            }
                        }
                    };

                    for path in due_paths {
                        let entry = worker_entries.lock().ok().and_then(|guard| {
                            guard
                                .iter()
                                .find(|candidate| candidate.path == path && !candidate.paused)
                                .cloned()
                        });
                        if let Some(entry) = entry {
                            if let Err(error) = trigger_directory_scan(
                                |method, params| worker_backend.request(method, params),
                                &entry.path,
                                entry.collection_id.as_deref(),
                                &worker_runtime,
                            ) {
                                eprintln!(
                                    "directory watch scan failed for {}: {error}",
                                    entry.path.display()
                                );
                            }
                        }
                    }
                }
            })
            .map_err(|error| format!("failed to start directory watch sync worker: {error}"))?;

        Ok(Self {
            config_path,
            entries,
            watcher: Arc::new(Mutex::new(watcher)),
            backend,
            queue,
            runtime,
        })
    }

    fn status_for(&self, entry: &WatchedDirectory) -> WatchedDirectoryStatus {
        let pending_sync = self
            .queue
            .0
            .lock()
            .map(|guard| guard.contains(&entry.path))
            .unwrap_or(false);
        let runtime_info = self
            .runtime
            .lock()
            .ok()
            .and_then(|guard| guard.get(&entry.path).cloned())
            .unwrap_or_default();
        WatchedDirectoryStatus {
            path: entry.path.to_string_lossy().to_string(),
            collection_id: entry.collection_id.clone(),
            paused: entry.paused,
            exists: entry.path.is_dir(),
            pending_sync,
            last_synced_at: runtime_info.last_synced_at,
            last_error: runtime_info.last_error,
        }
    }

    pub(crate) fn list_statuses(&self) -> Result<Vec<WatchedDirectoryStatus>, String> {
        let entries = self
            .entries
            .lock()
            .map_err(|_| "directory watch registry is unavailable")?
            .clone();
        Ok(entries.iter().map(|entry| self.status_for(entry)).collect())
    }

    pub(crate) fn watch_directory(
        &self,
        path: PathBuf,
        collection_id: Option<String>,
    ) -> Result<WatchedDirectoryStatus, String> {
        let path = std::fs::canonicalize(path)
            .map_err(|error| format!("failed to normalize watched directory: {error}"))?;
        if !path.is_dir() {
            return Err("watched path must be a directory".into());
        }
        if let Some(id) = collection_id.as_deref() {
            Uuid::parse_str(id).map_err(|_| "watched collection ID is invalid")?;
        }
        let mut entries = self
            .entries
            .lock()
            .map_err(|_| "directory watch registry is unavailable")?;
        let updated = if let Some(existing) = entries.iter_mut().find(|entry| entry.path == path) {
            existing.collection_id = collection_id;
            if existing.paused {
                self.watcher
                    .lock()
                    .map_err(|_| "directory watcher is unavailable")?
                    .watch(&path, RecursiveMode::Recursive)
                    .map_err(|error| format!("failed to resume watched directory: {error}"))?;
                existing.paused = false;
            }
            existing.clone()
        } else {
            if entries.len() >= MAX_WATCHED_DIRECTORIES {
                return Err("directory watch limit exceeded".into());
            }
            self.watcher
                .lock()
                .map_err(|_| "directory watcher is unavailable")?
                .watch(&path, RecursiveMode::Recursive)
                .map_err(|error| format!("failed to watch directory: {error}"))?;
            let entry = WatchedDirectory {
                path,
                collection_id,
                paused: false,
            };
            entries.push(entry.clone());
            entry
        };
        persist_entries(&self.config_path, &entries)?;
        drop(entries);
        Ok(self.status_for(&updated))
    }

    pub(crate) fn unwatch_directory(&self, path: PathBuf) -> Result<(), String> {
        let canonical = std::fs::canonicalize(&path).unwrap_or(path.clone());
        let mut entries = self
            .entries
            .lock()
            .map_err(|_| "directory watch registry is unavailable")?;
        let Some(index) = entries
            .iter()
            .position(|entry| entry.path == canonical || entry.path == path)
        else {
            return Ok(());
        };
        let removed = entries.remove(index);
        if let Ok(mut watcher) = self.watcher.lock() {
            let _ = watcher.unwatch(&removed.path);
        }
        if let Ok(mut queue) = self.queue.0.lock() {
            queue.remove(&removed.path);
        }
        if let Ok(mut stats) = self.runtime.lock() {
            stats.remove(&removed.path);
        }
        persist_entries(&self.config_path, &entries)
    }

    pub(crate) fn set_paused(
        &self,
        path: PathBuf,
        paused: bool,
    ) -> Result<WatchedDirectoryStatus, String> {
        let canonical = std::fs::canonicalize(&path).unwrap_or(path.clone());
        let mut entries = self
            .entries
            .lock()
            .map_err(|_| "directory watch registry is unavailable")?;
        let (changed, snapshot) = {
            let Some(entry) = entries
                .iter_mut()
                .find(|entry| entry.path == canonical || entry.path == path)
            else {
                return Err("watched directory not found".into());
            };
            let changed = entry.paused != paused;
            if changed {
                let mut watcher = self
                    .watcher
                    .lock()
                    .map_err(|_| "directory watcher is unavailable")?;
                if paused {
                    let _ = watcher.unwatch(&entry.path);
                    if let Ok(mut queue) = self.queue.0.lock() {
                        queue.remove(&entry.path);
                    }
                } else {
                    if !entry.path.is_dir() {
                        return Err("cannot resume monitoring: directory no longer exists".into());
                    }
                    watcher
                        .watch(&entry.path, RecursiveMode::Recursive)
                        .map_err(|error| format!("failed to resume watched directory: {error}"))?;
                }
                entry.paused = paused;
            }
            (changed, entry.clone())
        };
        if changed {
            persist_entries(&self.config_path, &entries)?;
        }
        drop(entries);
        Ok(self.status_for(&snapshot))
    }

    pub(crate) fn sync_now(&self, path: PathBuf) -> Result<WatchedDirectoryStatus, String> {
        let canonical = std::fs::canonicalize(&path).unwrap_or(path.clone());
        let entry = self
            .entries
            .lock()
            .map_err(|_| "directory watch registry is unavailable")?
            .iter()
            .find(|entry| entry.path == canonical || entry.path == path)
            .cloned()
            .ok_or_else(|| "watched directory not found".to_string())?;
        if !entry.path.is_dir() {
            return Err("cannot sync: watched directory no longer exists".into());
        }
        if let Ok(mut queue) = self.queue.0.lock() {
            queue.remove(&entry.path);
        }
        trigger_directory_scan(
            |method, params| self.backend.request(method, params),
            &entry.path,
            entry.collection_id.as_deref(),
            &self.runtime,
        )?;
        Ok(self.status_for(&entry))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn access_events_from_scanning_or_viewing_do_not_enqueue_another_scan() {
        for kind in [
            EventKind::Access(AccessKind::Open(AccessMode::Any)),
            EventKind::Access(AccessKind::Open(AccessMode::Read)),
            EventKind::Access(AccessKind::Read),
            EventKind::Access(AccessKind::Close(AccessMode::Read)),
            EventKind::Modify(ModifyKind::Metadata(MetadataKind::AccessTime)),
        ] {
            assert!(!affects_directory_catalog(kind), "{kind:?}");
        }
    }

    #[test]
    fn catalog_changes_still_schedule_scans() {
        use notify::event::{CreateKind, DataChange, RemoveKind, RenameMode};

        for kind in [
            EventKind::Create(CreateKind::File),
            EventKind::Modify(ModifyKind::Data(DataChange::Any)),
            EventKind::Access(AccessKind::Close(AccessMode::Write)),
            EventKind::Modify(ModifyKind::Metadata(MetadataKind::WriteTime)),
            EventKind::Modify(ModifyKind::Name(RenameMode::Both)),
            EventKind::Remove(RemoveKind::File),
        ] {
            assert!(affects_directory_catalog(kind), "{kind:?}");
        }
    }

    #[test]
    fn watched_directory_submits_scan_contract_with_optional_collection() {
        let path = std::env::temp_dir().join("alice watched 图片");
        let runtime = Mutex::new(HashMap::new());
        let collection = Uuid::now_v7().to_string();
        for collection_id in [None, Some(collection.as_str())] {
            let start = now_epoch_ms();
            trigger_directory_scan(
                |method, mut params| {
                    assert_eq!(method, "directories.scan");
                    let id = params.remove("id").unwrap();
                    assert_eq!(
                        Uuid::parse_str(id.as_str().unwrap())
                            .unwrap()
                            .get_version_num(),
                        7
                    );
                    let timestamp = params.remove("createdAt").unwrap().as_u64().unwrap();
                    assert!((start..=now_epoch_ms()).contains(&timestamp));
                    assert_eq!(
                        Value::Object(params),
                        serde_json::json!({
                            "schemaVersion": 1,
                            "root": path,
                            "collectionId": collection_id,
                        })
                    );
                    Ok(Value::Null)
                },
                &path,
                collection_id,
                &runtime,
            )
            .unwrap();
            let stats = runtime.lock().unwrap();
            assert!(stats[&path].last_synced_at.is_some());
            assert!(stats[&path].last_error.is_none());
        }
    }

    #[test]
    fn trailing_edge_debounce_coalesces_burst_and_never_drops_tail() {
        let mut queue = PendingSyncQueue::default();
        let dir = PathBuf::from("/tmp/watch-a");
        let t0 = Instant::now();

        queue.mark_dirty(dir.clone(), t0);
        assert!(queue.take_due(t0 + Duration::from_millis(500)).is_empty());

        // Another burst event arrives at +800ms: extends quiet deadline to +2000ms.
        queue.mark_dirty(dir.clone(), t0 + Duration::from_millis(800));
        assert!(queue.take_due(t0 + Duration::from_millis(1500)).is_empty());

        // After quiet window expires at +2000ms, directory becomes due once.
        let due = queue.take_due(t0 + Duration::from_millis(2000));
        assert_eq!(due, vec![dir.clone()]);
        assert!(!queue.contains(&dir));
    }

    #[test]
    fn max_debounce_wait_prevents_starvation_under_continuous_writes() {
        let mut queue = PendingSyncQueue::default();
        let dir = PathBuf::from("/tmp/watch-stream");
        let t0 = Instant::now();

        // Simulate continuous writes every 500ms for 8 seconds.
        for step in 0..=16 {
            queue.mark_dirty(dir.clone(), t0 + Duration::from_millis(step * 500));
        }

        // At +7999ms, still waiting; at +8000ms (MAX_DEBOUNCE_WAIT), must flush!
        assert!(queue.take_due(t0 + Duration::from_millis(7999)).is_empty());
        let due = queue.take_due(t0 + MAX_DEBOUNCE_WAIT);
        assert_eq!(due, vec![dir]);
    }

    #[test]
    fn parse_watched_directories_is_backward_compatible_without_paused_field() {
        let dir = std::env::temp_dir();
        let json = serde_json::json!([
            { "path": dir, "collectionId": null }
        ])
        .to_string();
        let parsed = parse_watched_directories(json.as_bytes());
        assert_eq!(parsed.len(), 1);
        assert!(!parsed[0].paused);
    }

    #[test]
    fn remove_clears_pending_sync_entry() {
        let mut queue = PendingSyncQueue::default();
        let dir = PathBuf::from("/tmp/watch-remove");
        let t0 = Instant::now();
        queue.mark_dirty(dir.clone(), t0);
        assert!(queue.contains(&dir));
        queue.remove(&dir);
        assert!(!queue.contains(&dir));
        assert!(queue.next_deadline().is_none());
    }
}
