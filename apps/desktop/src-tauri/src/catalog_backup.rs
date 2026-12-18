use crate::backend_process::{BackendProcess, BackendState};
use crate::inference_runtime::RuntimeState;
use serde::{Deserialize, Serialize};
use serde_json::json;
use sha2::{Digest, Sha256};
use std::{
    fs::File,
    io::{Read, Write},
    path::{Path, PathBuf},
    sync::Arc,
    time::Duration,
};
use tauri::{AppHandle, Emitter, State};
use zip::{write::SimpleFileOptions, CompressionMethod, ZipArchive, ZipWriter};

const BACKUP_FORMAT: &str = "alice-catalog-backup";
const BACKUP_VERSION: u64 = 1;
const DATABASE_ENTRY: &str = "catalog.sqlite3";
const MANIFEST_ENTRY: &str = "backup-manifest.json";
const SQLITE_HEADER: &[u8; 16] = b"SQLite format 3\0";
const MAX_MANIFEST_BYTES: u64 = 1024 * 1024;
const MAX_DATABASE_BYTES: u64 = 8 * 1024 * 1024 * 1024;

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct CatalogBackupManifest {
    pub format: String,
    pub version: u64,
    pub app_version: String,
    pub created_at: i64,
    pub schema_version: i64,
    pub database_file: String,
    pub database_size: u64,
    pub database_sha256: String,
    pub image_count: u64,
    pub collection_count: u64,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct CatalogBackupInfo {
    pub path: String,
    pub created_at: i64,
    pub schema_version: i64,
    pub file_size: u64,
    pub database_size: u64,
    pub database_sha256: String,
    pub image_count: u64,
    pub collection_count: u64,
}

fn valid_sha256(value: &str) -> bool {
    value.len() == 64
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

fn copy_and_hash_sqlite(
    input: &mut impl Read,
    output: Option<&mut File>,
    max_bytes: u64,
) -> Result<(u64, String), String> {
    let mut output = output;
    let mut hasher = Sha256::new();
    let mut buffer = vec![0_u8; 64 * 1024];
    let mut header = Vec::with_capacity(SQLITE_HEADER.len());
    let mut total = 0_u64;
    let mut limited = input.take(max_bytes.saturating_add(1));
    loop {
        let count = limited
            .read(&mut buffer)
            .map_err(|error| format!("读取数据库快照失败：{error}"))?;
        if count == 0 {
            break;
        }
        total += count as u64;
        if total > max_bytes {
            return Err("数据库快照超出大小上限".into());
        }
        if header.len() < SQLITE_HEADER.len() {
            let need = SQLITE_HEADER.len() - header.len();
            header.extend_from_slice(&buffer[..count.min(need)]);
        }
        hasher.update(&buffer[..count]);
        if let Some(writer) = output.as_deref_mut() {
            writer
                .write_all(&buffer[..count])
                .map_err(|error| format!("写入数据库快照失败：{error}"))?;
        }
    }
    if header.as_slice() != SQLITE_HEADER {
        return Err("备份包中的数据库文件不是有效的 SQLite 3 格式".into());
    }
    Ok((total, format!("{:x}", hasher.finalize())))
}

pub(crate) fn package_sqlite_snapshot(
    sqlite_path: &Path,
    destination: &Path,
    created_at: i64,
    schema_version: i64,
    image_count: u64,
    collection_count: u64,
) -> Result<CatalogBackupInfo, String> {
    if !destination.is_absolute() {
        return Err("备份目标路径必须是绝对路径".into());
    }
    let parent = destination
        .parent()
        .ok_or_else(|| "备份目标路径缺少父目录".to_string())?;
    std::fs::create_dir_all(parent).map_err(|error| format!("创建备份目录失败：{error}"))?;

    let mut staged = tempfile::NamedTempFile::new_in(parent)
        .map_err(|error| format!("创建临时备份文件失败：{error}"))?;
    let mut archive = ZipWriter::new(staged.as_file_mut());
    let options = SimpleFileOptions::default()
        .compression_method(CompressionMethod::Deflated)
        .unix_permissions(0o600);

    archive
        .start_file(DATABASE_ENTRY, options)
        .map_err(|error| format!("写入备份数据库条目失败：{error}"))?;
    let mut source_file =
        File::open(sqlite_path).map_err(|error| format!("打开数据库快照失败：{error}"))?;
    let mut hasher = Sha256::new();
    let mut buffer = vec![0_u8; 64 * 1024];
    let mut header = Vec::with_capacity(SQLITE_HEADER.len());
    let mut database_size = 0_u64;
    loop {
        let count = source_file
            .read(&mut buffer)
            .map_err(|error| format!("读取数据库快照失败：{error}"))?;
        if count == 0 {
            break;
        }
        database_size += count as u64;
        if database_size > MAX_DATABASE_BYTES {
            return Err("数据库快照超出备份大小上限".into());
        }
        if header.len() < SQLITE_HEADER.len() {
            let need = SQLITE_HEADER.len() - header.len();
            header.extend_from_slice(&buffer[..count.min(need)]);
        }
        hasher.update(&buffer[..count]);
        archive
            .write_all(&buffer[..count])
            .map_err(|error| format!("写入备份压缩包失败：{error}"))?;
    }
    if header.as_slice() != SQLITE_HEADER {
        return Err("导出的快照不是有效的 SQLite 3 数据库".into());
    }
    let database_sha256 = format!("{:x}", hasher.finalize());

    let manifest = CatalogBackupManifest {
        format: BACKUP_FORMAT.into(),
        version: BACKUP_VERSION,
        app_version: env!("CARGO_PKG_VERSION").into(),
        created_at,
        schema_version,
        database_file: DATABASE_ENTRY.into(),
        database_size,
        database_sha256: database_sha256.clone(),
        image_count,
        collection_count,
    };
    let manifest_bytes = serde_json::to_vec_pretty(&manifest)
        .map_err(|error| format!("序列化备份清单失败：{error}"))?;
    archive
        .start_file(MANIFEST_ENTRY, options)
        .map_err(|error| format!("写入备份清单条目失败：{error}"))?;
    archive
        .write_all(&manifest_bytes)
        .map_err(|error| format!("写入备份清单失败：{error}"))?;
    archive
        .finish()
        .map_err(|error| format!("完成备份包封装失败：{error}"))?;
    staged
        .as_file()
        .sync_all()
        .map_err(|error| format!("同步备份文件到磁盘失败：{error}"))?;
    staged
        .persist(destination)
        .map_err(|error| format!("保存备份文件失败：{error}"))?;
    let file_size = std::fs::metadata(destination)
        .map(|meta| meta.len())
        .unwrap_or(0);
    Ok(CatalogBackupInfo {
        path: destination.to_string_lossy().into_owned(),
        created_at,
        schema_version,
        file_size,
        database_size,
        database_sha256,
        image_count,
        collection_count,
    })
}

pub(crate) fn verify_or_extract_backup(
    source: &Path,
    extract_destination: Option<&Path>,
) -> Result<CatalogBackupInfo, String> {
    if !source.is_absolute() || !source.is_file() {
        return Err("请选择有效的绝对路径备份文件（.alicebackup）".into());
    }
    let file_size = std::fs::metadata(source)
        .map_err(|error| format!("读取备份文件信息失败：{error}"))?
        .len();
    let file = File::open(source).map_err(|error| format!("打开备份文件失败：{error}"))?;
    let mut archive =
        ZipArchive::new(file).map_err(|error| format!("备份文件不是有效的 ZIP 归档：{error}"))?;
    if archive.len() != 2 {
        return Err("备份文件结构无效（应仅包含数据库快照与清单）".into());
    }
    for index in 0..archive.len() {
        let entry = archive
            .by_index(index)
            .map_err(|error| format!("读取备份条目失败：{error}"))?;
        let name = entry.name();
        if name != DATABASE_ENTRY && name != MANIFEST_ENTRY {
            return Err(format!("备份包包含未声明条目：{name}"));
        }
    }

    let manifest: CatalogBackupManifest = {
        let mut entry = archive
            .by_name(MANIFEST_ENTRY)
            .map_err(|_| "备份包缺少 backup-manifest.json".to_string())?;
        if entry.size() > MAX_MANIFEST_BYTES {
            return Err("备份清单体积异常".into());
        }
        let mut bytes = Vec::new();
        (&mut entry)
            .take(MAX_MANIFEST_BYTES + 1)
            .read_to_end(&mut bytes)
            .map_err(|error| format!("读取备份清单失败：{error}"))?;
        serde_json::from_slice(&bytes).map_err(|error| format!("解析备份清单失败：{error}"))?
    };
    if manifest.format != BACKUP_FORMAT || manifest.version != BACKUP_VERSION {
        return Err("不支持的备份格式或版本".into());
    }
    if manifest.database_file != DATABASE_ENTRY || !valid_sha256(&manifest.database_sha256) {
        return Err("备份清单声明无效".into());
    }
    if manifest.schema_version < 1 || manifest.schema_version > 10 {
        return Err(format!(
            "备份数据库 schema 版本（v{}）不兼容当前应用",
            manifest.schema_version
        ));
    }

    let mut db_entry = archive
        .by_name(DATABASE_ENTRY)
        .map_err(|_| "备份包缺少 catalog.sqlite3".to_string())?;
    if db_entry.size() > MAX_DATABASE_BYTES || db_entry.size() != manifest.database_size {
        return Err("备份数据库体积与清单不一致".into());
    }
    let mut output_file = match extract_destination {
        Some(path) => Some(
            File::options()
                .write(true)
                .create_new(true)
                .open(path)
                .map_err(|error| format!("创建临时恢复数据库失败：{error}"))?,
        ),
        None => None,
    };
    let (actual_size, actual_sha256) =
        copy_and_hash_sqlite(&mut db_entry, output_file.as_mut(), manifest.database_size)?;
    if actual_size != manifest.database_size || actual_sha256 != manifest.database_sha256 {
        return Err("备份数据库校验和（SHA-256）不匹配，文件可能已损坏".into());
    }
    if let Some(file) = output_file.as_ref() {
        file.sync_all()
            .map_err(|error| format!("同步恢复数据库失败：{error}"))?;
    }

    Ok(CatalogBackupInfo {
        path: source.to_string_lossy().into_owned(),
        created_at: manifest.created_at,
        schema_version: manifest.schema_version,
        file_size,
        database_size: manifest.database_size,
        database_sha256: manifest.database_sha256,
        image_count: manifest.image_count,
        collection_count: manifest.collection_count,
    })
}

fn sidecar_path(db_path: &Path, suffix: &str) -> PathBuf {
    let mut os = db_path.as_os_str().to_os_string();
    os.push(suffix);
    PathBuf::from(os)
}

fn remove_wal_sidecars(db_path: &Path) {
    for suffix in ["-wal", "-shm"] {
        let _ = std::fs::remove_file(sidecar_path(db_path, suffix));
    }
}

fn backup_sqlite_with_sidecars(live_db: &Path, rollback_db: &Path) -> Result<(), String> {
    if !live_db.exists() {
        return Ok(());
    }
    std::fs::copy(live_db, rollback_db)
        .map_err(|error| format!("创建恢复前安全副本失败：{error}"))?;
    for suffix in ["-wal", "-shm"] {
        let src = sidecar_path(live_db, suffix);
        if src.exists() {
            let dst = sidecar_path(rollback_db, suffix);
            std::fs::copy(&src, &dst)
                .map_err(|error| format!("备份 SQLite 事务日志（{suffix}）失败：{error}"))?;
        }
    }
    Ok(())
}

fn restore_sqlite_with_sidecars(rollback_db: &Path, live_db: &Path) -> Result<(), String> {
    remove_wal_sidecars(live_db);
    if !rollback_db.exists() {
        return Err("恢复前安全副本不存在".into());
    }
    std::fs::copy(rollback_db, live_db)
        .map_err(|error| format!("写回原数据库副本失败：{error}"))?;
    for suffix in ["-wal", "-shm"] {
        let src = sidecar_path(rollback_db, suffix);
        if src.exists() {
            let dst = sidecar_path(live_db, suffix);
            std::fs::copy(&src, &dst)
                .map_err(|error| format!("写回 SQLite 事务日志（{suffix}）失败：{error}"))?;
        }
    }
    Ok(())
}

fn start_and_verify_backend(
    app: &AppHandle,
    sidecar: &Path,
    live_db: &Path,
    runtime_dir: Option<&Path>,
) -> Result<BackendProcess, String> {
    let backend = BackendProcess::start(app.clone(), sidecar, live_db, runtime_dir)?;
    if let Err(verify_error) = backend.verify_catalog_ready(Duration::from_secs(15)) {
        backend.graceful_stop(Duration::from_secs(3));
        return Err(verify_error);
    }
    Ok(backend)
}

#[tauri::command]
pub(crate) async fn catalog_backup_create(
    backend_state: State<'_, BackendState>,
    destination: PathBuf,
) -> Result<CatalogBackupInfo, String> {
    let backend = backend_state.handle.clone();
    let data_dir = backend_state.data_dir.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let staging_dir = tempfile::Builder::new()
            .prefix(".catalog-backup-")
            .tempdir_in(&data_dir)
            .map_err(|error| format!("创建临时备份目录失败：{error}"))?;
        let snapshot_path = staging_dir.path().join(DATABASE_ENTRY);
        let Value::Object(params) = json!({
            "schemaVersion": 1,
            "destination": snapshot_path.to_string_lossy(),
        }) else {
            return Err("invalid backup request".into());
        };
        let response = backend.request("catalog.backup", params)?;
        let schema_version = response["schemaVersionDb"].as_i64().unwrap_or(10);
        let image_count = response["imageCount"].as_u64().unwrap_or(0);
        let collection_count = response["collectionCount"].as_u64().unwrap_or(0);
        let created_at = chrono::Utc::now().timestamp_millis();
        package_sqlite_snapshot(
            &snapshot_path,
            &destination,
            created_at,
            schema_version,
            image_count,
            collection_count,
        )
    })
    .await
    .map_err(|error| format!("备份任务执行失败：{error}"))?
}

#[tauri::command]
pub(crate) async fn catalog_backup_inspect(source: PathBuf) -> Result<CatalogBackupInfo, String> {
    tauri::async_runtime::spawn_blocking(move || verify_or_extract_backup(&source, None))
        .await
        .map_err(|error| format!("检查备份文件失败：{error}"))?
}

#[tauri::command]
pub(crate) async fn catalog_backup_restore(
    app: AppHandle,
    backend_state: State<'_, BackendState>,
    runtime_state: State<'_, Arc<RuntimeState>>,
    source: PathBuf,
) -> Result<CatalogBackupInfo, String> {
    let data_dir = backend_state.data_dir.clone();
    let bundled_runtime = backend_state.bundled_runtime.clone();
    let handle = backend_state.handle.clone();
    let restart_lock = Arc::clone(&backend_state.restart_lock);
    let runtime = Arc::clone(runtime_state.inner());

    tauri::async_runtime::spawn_blocking(move || {
        let _lock = restart_lock
            .lock()
            .map_err(|_| "后端重启锁不可用".to_string())?;

        // Extract and verify backup archive before stopping the running backend.
        let staging_dir = tempfile::Builder::new()
            .prefix(".catalog-restore-")
            .tempdir_in(&data_dir)
            .map_err(|error| format!("创建恢复暂存目录失败：{error}"))?;
        let staged_db = staging_dir.path().join(DATABASE_ENTRY);
        let info = verify_or_extract_backup(&source, Some(&staged_db))?;

        let live_db = data_dir.join(DATABASE_ENTRY);
        let rollback_db = data_dir.join(format!(
            "catalog.sqlite3.pre-restore-{}.bak",
            chrono::Utc::now().timestamp_millis()
        ));
        let runtime_dir = runtime.active_directory().or(bundled_runtime);
        let sidecar = runtime.sidecar();

        let rollback_and_restart = |primary_error: String| -> String {
            let file_restore = if rollback_db.exists() {
                restore_sqlite_with_sidecars(&rollback_db, &live_db)
            } else {
                Ok(())
            };
            match file_restore {
                Ok(()) => {
                    match start_and_verify_backend(&app, &sidecar, &live_db, runtime_dir.as_deref()) {
                        Ok(fallback) => {
                            let _ = handle.swap(Arc::new(fallback));
                            let _ = app.emit(
                                "backend-event",
                                serde_json::json!({
                                    "v": 1,
                                    "event": "backend.restarted",
                                    "data": { "reason": "catalog.restore_rolled_back" }
                                }),
                            );
                            format!("{primary_error}；已自动回滚并重新验证原库。")
                        }
                        Err(restart_error) => format!(
                            "{primary_error}；原库文件已回滚，但服务重启验证失败（{restart_error}）。恢复前副本保留在：{}",
                            rollback_db.display()
                        ),
                    }
                }
                Err(restore_error) => format!(
                    "{primary_error}；自动回滚原库失败（{restore_error}）。恢复前安全副本保留在：{}",
                    rollback_db.display()
                ),
            }
        };

        // First try to create a self-contained, integrity-checked SQLite rollback snapshot
        // via VACUUM INTO while the backend is still running (captures any uncheckpointed WAL).
        let mut rollback_from_vacuum = false;
        if live_db.exists() {
            if let Value::Object(backup_params) = json!({
                "schemaVersion": 1,
                "destination": rollback_db.to_string_lossy(),
            }) {
                if handle.request("catalog.backup", backup_params).is_ok() && rollback_db.exists() {
                    rollback_from_vacuum = true;
                } else {
                    let _ = std::fs::remove_file(&rollback_db);
                }
            }
        }

        // Gracefully close stdin so SQLite checkpoints WAL and exits cleanly before swapping files.
        handle.graceful_stop(Duration::from_secs(5));
        if !rollback_from_vacuum {
            if let Err(backup_error) = backup_sqlite_with_sidecars(&live_db, &rollback_db) {
                if let Ok(restarted) =
                    start_and_verify_backend(&app, &sidecar, &live_db, runtime_dir.as_deref())
                {
                    let _ = handle.swap(Arc::new(restarted));
                }
                return Err(backup_error);
            }
        }
        remove_wal_sidecars(&live_db);

        if let Err(error) = std::fs::rename(&staged_db, &live_db)
            .or_else(|_| std::fs::copy(&staged_db, &live_db).map(|_| ()))
        {
            return Err(rollback_and_restart(format!("替换本地数据库失败：{error}")));
        }

        match start_and_verify_backend(&app, &sidecar, &live_db, runtime_dir.as_deref()) {
            Ok(new_backend) => {
                let _ = handle.swap(Arc::new(new_backend));
                let _ = app.emit(
                    "backend-event",
                    serde_json::json!({
                        "v": 1,
                        "event": "backend.restarted",
                        "data": { "reason": "catalog.restored" }
                    }),
                );
                Ok(info)
            }
            Err(start_error) => Err(rollback_and_restart(format!(
                "恢复后的数据库启动或校验失败：{start_error}"
            ))),
        }
    })
    .await
    .map_err(|error| format!("恢复任务执行失败：{error}"))?
}

use serde_json::Value;

#[cfg(test)]
mod tests {
    use super::*;

    fn fake_sqlite_bytes() -> Vec<u8> {
        let mut bytes = Vec::with_capacity(4096);
        bytes.extend_from_slice(SQLITE_HEADER);
        bytes.resize(4096, 0x2a);
        bytes
    }

    #[test]
    fn backup_package_inspect_and_extract_round_trip() {
        let root = tempfile::tempdir().expect("tempdir");
        let db = root.path().join("catalog.sqlite3");
        let bytes = fake_sqlite_bytes();
        std::fs::write(&db, &bytes).expect("write db");
        let archive = root.path().join("library.alicebackup");
        let info = package_sqlite_snapshot(&db, &archive, 1_700_000_000_000, 6, 42, 3)
            .expect("package should succeed");
        assert_eq!(info.image_count, 42);
        assert_eq!(info.collection_count, 3);
        assert_eq!(info.database_size, bytes.len() as u64);

        let inspected = verify_or_extract_backup(&archive, None).expect("inspect should pass");
        assert_eq!(inspected.database_sha256, info.database_sha256);
        assert_eq!(inspected.schema_version, 6);

        let extracted = root.path().join("restored.sqlite3");
        let restored =
            verify_or_extract_backup(&archive, Some(&extracted)).expect("extract should pass");
        assert_eq!(restored.database_sha256, info.database_sha256);
        assert_eq!(std::fs::read(&extracted).expect("read extracted"), bytes);
    }

    #[test]
    fn backup_rejects_tampered_checksum_and_non_sqlite_payload() {
        let root = tempfile::tempdir().expect("tempdir");
        let bad_db = root.path().join("not-sqlite.bin");
        std::fs::write(&bad_db, b"definitely not sqlite").expect("write bad file");
        let archive = root.path().join("bad.alicebackup");
        assert!(package_sqlite_snapshot(&bad_db, &archive, 1, 6, 0, 0)
            .unwrap_err()
            .contains("SQLite 3"));

        let good_db = root.path().join("good.sqlite3");
        std::fs::write(&good_db, fake_sqlite_bytes()).expect("write db");
        let tampered = root.path().join("tampered.alicebackup");
        {
            let file = File::create(&tampered).expect("create");
            let mut zip = ZipWriter::new(file);
            let opts = SimpleFileOptions::default().compression_method(CompressionMethod::Stored);
            zip.start_file(DATABASE_ENTRY, opts).unwrap();
            zip.write_all(&fake_sqlite_bytes()).unwrap();
            zip.start_file(MANIFEST_ENTRY, opts).unwrap();
            let manifest = CatalogBackupManifest {
                format: BACKUP_FORMAT.into(),
                version: BACKUP_VERSION,
                app_version: "0.1.3".into(),
                created_at: 1,
                schema_version: 6,
                database_file: DATABASE_ENTRY.into(),
                database_size: 4096,
                database_sha256: "0".repeat(64),
                image_count: 1,
                collection_count: 1,
            };
            zip.write_all(&serde_json::to_vec(&manifest).unwrap())
                .unwrap();
            zip.finish().unwrap();
        }
        assert!(verify_or_extract_backup(&tampered, None)
            .unwrap_err()
            .contains("SHA-256"));
    }

    #[test]
    fn sqlite_rollback_preserves_and_restores_wal_and_shm_sidecars() {
        let root = tempfile::tempdir().expect("tempdir");
        let live_db = root.path().join("catalog.sqlite3");
        let live_wal = sidecar_path(&live_db, "-wal");
        let live_shm = sidecar_path(&live_db, "-shm");
        let rollback_db = root.path().join("catalog.sqlite3.pre-restore.bak");

        std::fs::write(&live_db, b"main-db-v1").expect("write live db");
        std::fs::write(&live_wal, b"wal-v1").expect("write wal");
        std::fs::write(&live_shm, b"shm-v1").expect("write shm");

        backup_sqlite_with_sidecars(&live_db, &rollback_db).expect("backup should succeed");
        std::fs::write(&live_db, b"corrupt-db-v2").expect("overwrite live db");
        remove_wal_sidecars(&live_db);
        assert!(!live_wal.exists() && !live_shm.exists());

        restore_sqlite_with_sidecars(&rollback_db, &live_db).expect("restore should succeed");
        assert_eq!(std::fs::read(&live_db).unwrap(), b"main-db-v1");
        assert_eq!(std::fs::read(&live_wal).unwrap(), b"wal-v1");
        assert_eq!(std::fs::read(&live_shm).unwrap(), b"shm-v1");
    }
}
