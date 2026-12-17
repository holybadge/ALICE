use std::{
    fs::{self, File, OpenOptions},
    io::Write,
    path::{Path, PathBuf},
};

/// Exclusive OS file lock ensuring only one ALICE desktop instance operates on
/// a given catalog data directory at a time (preventing SQLite WAL contention
/// and duplicate directory-watcher scans).
pub(crate) struct SingleInstanceGuard {
    _file: File,
    path: PathBuf,
}

impl SingleInstanceGuard {
    pub(crate) fn acquire(data_dir: &Path) -> Result<Self, String> {
        fs::create_dir_all(data_dir)
            .map_err(|error| format!("failed to prepare app data directory for lock: {error}"))?;
        let lock_path = data_dir.join("alice.instance.lock");
        let mut file = OpenOptions::new()
            .create(true)
            .read(true)
            .write(true)
            .truncate(false)
            .open(&lock_path)
            .map_err(|error| format!("failed to open instance lock file: {error}"))?;
        file.try_lock().map_err(|error| {
            format!(
                "another ALICE instance is already using {} ({error})",
                data_dir.display()
            )
        })?;
        let _ = file.set_len(0);
        let _ = writeln!(file, "{}", std::process::id());
        let _ = file.sync_data();
        Ok(Self {
            _file: file,
            path: lock_path,
        })
    }

    #[cfg(test)]
    pub(crate) fn path(&self) -> &Path {
        &self.path
    }
}

impl Drop for SingleInstanceGuard {
    fn drop(&mut self) {
        let _ = &self.path;
    }
}

#[cfg(test)]
mod tests {
    use super::SingleInstanceGuard;

    #[test]
    fn single_instance_blocks_second_holder_and_releases_on_drop() {
        let dir = tempfile::tempdir().expect("temp dir should create");
        let first = SingleInstanceGuard::acquire(dir.path()).expect("first lock should succeed");
        assert!(first.path().is_file());
        let second = SingleInstanceGuard::acquire(dir.path());
        assert!(
            second.is_err(),
            "second instance should be rejected while first holds lock"
        );
        drop(first);
        let third = SingleInstanceGuard::acquire(dir.path());
        assert!(
            third.is_ok(),
            "lock should become acquirable after first guard drops"
        );
    }
}
