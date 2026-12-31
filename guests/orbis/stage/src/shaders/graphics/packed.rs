use super::{BoxError, Catalog};
use std::fs;
use std::path::Path;

impl Catalog {
    /// Packed files have no guest mapping. Reserve the first 4 KiB of the
    /// file-relative diagnostic namespace so a source never looks null.
    pub(in crate::shaders) fn packed_files(&mut self, dir: &Path) -> Result<(), BoxError> {
        const FILE_ORIGIN: u64 = 4 * 1024;
        let clean = dir.components().collect::<std::path::PathBuf>();
        let metadata = clean
            .symlink_metadata()
            .map_err(|e| format!("{}: cannot inspect packed directory: {e}", dir.display()))?;
        if !metadata.is_dir() {
            return Err(format!("{}: not a directory or is a symlink", dir.display()).into());
        }
        let mut files = Vec::new();
        for entry in fs::read_dir(dir)? {
            let entry = entry?;
            if !entry.file_type()?.is_file() {
                return Err(format!("{}: expected regular file", entry.path().display()).into());
            }
            files.push(entry.path());
        }
        if files.is_empty() {
            return Err(format!("{}: empty directory", dir.display()).into());
        }
        files.sort_unstable();
        for path in files {
            let bytes = fs::read(&path)
                .map_err(|e| format!("{}: cannot read packed file: {e}", path.display()))?;
            if !self.packed(FILE_ORIGIN, &bytes) {
                return Err(format!("{}: no packed graphics record", path.display()).into());
            }
        }
        Ok(())
    }
}
