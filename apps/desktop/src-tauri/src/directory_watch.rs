use crate::backend_process::{BackendEvent, BackendHandle, PROTOCOL_VERSION};
use notify::{Config as NotifyConfig, EventKind, RecommendedWatcher, RecursiveMode, Watcher};
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};
use std::{
    collections::HashMap,
    path::PathBuf,
    sync::{Arc, Mutex},
    thread,
    time::{Duration, Instant},
};
use tauri::{AppHandle, Emitter};

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct WatchedDirectory {
    pub(crate) path: PathBuf,
    pub(crate) collection_id: Option<String>,
}

#[derive(Clone)]
pub(crate) struct DirectoryWatchState {
    pub(crate) entries: Arc<Mutex<Vec<WatchedDirectory>>>,
    pub(crate) watcher: Arc<Mutex<RecommendedWatcher>>,
    pub(crate) config_path: PathBuf,
}

pub(crate) fn parse_watched_directories(bytes: &[u8]) -> Vec<WatchedDirectory> {
    let Ok(parsed) = serde_json::from_slice::<Vec<WatchedDirectory>>(bytes) else {
        return Vec::new();
    };
    let mut result = Vec::new();
    for entry in parsed {
        if result.len() >= 64
            || !entry.path.is_absolute()
            || entry
                .collection_id
                .as_deref()
                .is_some_and(|id| uuid::Uuid::parse_str(id).is_err())
            || result
                .iter()
                .any(|existing: &WatchedDirectory| existing.path == entry.path)
        {
            continue;
        }
        result.push(entry);
    }
    result
}

impl DirectoryWatchState {
    pub(crate) fn new(
        config_path: PathBuf,
        backend: BackendHandle,
        app: AppHandle,
    ) -> Result<Self, String> {
        let entries = Arc::new(Mutex::new(
            std::fs::read(&config_path)
                .ok()
                .map(|bytes| parse_watched_directories(&bytes))
                .unwrap_or_default(),
        ));
        let callback_entries = Arc::clone(&entries);
        let recent = Arc::new(Mutex::new(HashMap::<PathBuf, Instant>::new()));
        let callback_recent = Arc::clone(&recent);
        let watcher = RecommendedWatcher::new(
            move |event: notify::Result<notify::Event>| {
                let Ok(event) = event else { return };
                if matches!(event.kind, EventKind::Access(_)) {
                    return;
                }
                let entries = callback_entries
                    .lock()
                    .map(|items| items.clone())
                    .unwrap_or_default();
                for entry in entries {
                    if !event.paths.iter().any(|path| path.starts_with(&entry.path)) {
                        continue;
                    }
                    let now = Instant::now();
                    let should_run = callback_recent
                        .lock()
                        .map(|mut recent| {
                            if recent.get(&entry.path).is_some_and(|last| {
                                now.duration_since(*last) < Duration::from_millis(1500)
                            }) {
                                false
                            } else {
                                recent.insert(entry.path.clone(), now);
                                true
                            }
                        })
                        .unwrap_or(false);
                    if !should_run {
                        continue;
                    }
                    let backend = backend.clone();
                    thread::spawn(move || {
                        thread::sleep(Duration::from_millis(350));
                        let mut params = Map::new();
                        params.insert("schemaVersion".into(), Value::from(1));
                        params.insert("id".into(), Value::from(uuid::Uuid::now_v7().to_string()));
                        params.insert(
                            "root".into(),
                            Value::from(entry.path.to_string_lossy().to_string()),
                        );
                        params.insert(
                            "collectionId".into(),
                            entry.collection_id.map(Value::from).unwrap_or(Value::Null),
                        );
                        params.insert(
                            "createdAt".into(),
                            Value::from(chrono::Utc::now().timestamp_millis()),
                        );
                        let _ = backend.request("directories.scan", params);
                    });
                }
            },
            NotifyConfig::default(),
        )
        .map_err(|error| format!("failed to create directory watcher: {error}"))?;
        let watcher = Arc::new(Mutex::new(watcher));
        let restore_watcher = Arc::clone(&watcher);
        let restore_entries = entries
            .lock()
            .map_err(|_| "directory watch registry is unavailable")?
            .clone();
        thread::Builder::new()
            .name("alice-restore-directory-watches".into())
            .spawn(move || {
                for entry in restore_entries {
                    if !entry.path.is_dir() {
                        continue;
                    }
                    let result = restore_watcher
                        .lock()
                        .map_err(|_| "directory watcher is unavailable".to_string())
                        .and_then(|mut watcher| {
                            watcher
                                .watch(&entry.path, RecursiveMode::Recursive)
                                .map_err(|error| error.to_string())
                        });
                    if let Err(error) = result {
                        let _ = app.emit(
                            "backend-event",
                            BackendEvent {
                                v: PROTOCOL_VERSION,
                                event: "directoryWatch.restoreFailed".into(),
                                data: Map::from_iter([(
                                    "message".into(),
                                    Value::String(format!(
                                        "无法恢复目录监听 {}：{error}",
                                        entry.path.display()
                                    )),
                                )]),
                            },
                        );
                    }
                }
            })
            .map_err(|error| error.to_string())?;
        Ok(Self {
            entries,
            watcher,
            config_path,
        })
    }
}
