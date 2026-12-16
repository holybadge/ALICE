use std::{io, path::Path};

pub(crate) const DATA_DIR: &str = "ALICE_VIEWER_DATA_DIR";
pub(crate) const INFO_VISIBLE: &str = "ALICE_VIEWER_INFO_VISIBLE";
const FILE: &str = "native-viewer-sidebar.json";

pub(crate) fn load(dir: &Path) -> bool {
    std::fs::read(dir.join(FILE))
        .ok()
        .and_then(|bytes| serde_json::from_slice(&bytes).ok())
        .unwrap_or(true)
}

pub(super) fn save(dir: &Path, visible: bool) -> io::Result<()> {
    // Separate viewer processes may toggle concurrently. Publish only complete values.
    let mut file = tempfile::NamedTempFile::new_in(dir)?;
    serde_json::to_writer(&mut file, &visible)?;
    file.persist(dir.join(FILE))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sidebar_defaults_to_expanded_and_restores_both_choices() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path();
        assert!(load(path));
        std::fs::write(path.join(FILE), b"invalid").unwrap();
        assert!(load(path));
        save(path, false).unwrap();
        assert!(!load(path));
        save(path, true).unwrap();
        assert!(load(path));
        assert_eq!(std::fs::read_to_string(path.join(FILE)).unwrap(), "true");
    }
}
