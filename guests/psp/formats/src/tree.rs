//! A UMD file tree: an ISO image or an already extracted directory.

use std::path::{Component, Path, PathBuf};

use crate::error::{Error, Result};
use crate::sfo::Sfo;

/// The path of the disc's `PARAM.SFO`.
pub const PARAM_SFO: &str = "PSP_GAME/PARAM.SFO";
/// The path of the boot executable of a disc.
pub const EBOOT_BIN: &str = "PSP_GAME/SYSDIR/EBOOT.BIN";
/// The path of the alternative boot executable.
pub const BOOT_BIN: &str = "PSP_GAME/SYSDIR/BOOT.BIN";

/// A readable tree of files with `/`-separated, case-insensitive paths.
pub trait Tree {
    /// Reads a file.
    ///
    /// # Errors
    ///
    /// The file is missing or unreadable.
    fn read(&mut self, path: &str) -> Result<Vec<u8>>;

    /// Every file path, sorted.
    ///
    /// # Errors
    ///
    /// The tree is unreadable.
    fn files(&mut self) -> Result<Vec<String>>;

    /// The disc's `PARAM.SFO`.
    ///
    /// # Errors
    ///
    /// The file is missing or not an SFO.
    fn param_sfo(&mut self) -> Result<Sfo> {
        Ok(Sfo::parse(&self.read(PARAM_SFO)?)?)
    }

    /// The boot executable: `EBOOT.BIN`, else `BOOT.BIN`.
    ///
    /// # Errors
    ///
    /// Neither file exists.
    fn boot_executable(&mut self) -> Result<Vec<u8>> {
        match self.read(EBOOT_BIN) {
            Err(Error::NotFound(_)) => self.read(BOOT_BIN),
            other => other,
        }
    }
}

/// An extracted directory tree.
#[derive(Clone, Debug)]
pub struct DirTree {
    root: PathBuf,
}

impl DirTree {
    /// A tree rooted at a directory.
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into() }
    }

    fn resolve(&self, path: &str) -> Result<PathBuf> {
        let mut cur = self.root.clone();
        for part in path.split(['/', '\\']).filter(|p| !p.is_empty()) {
            if Path::new(part)
                .components()
                .any(|c| !matches!(c, Component::Normal(_)))
            {
                return Err(Error::Invalid("path escapes the tree"));
            }
            let next = cur.join(part);
            if next.exists() {
                cur = next;
                continue;
            }
            let hit = std::fs::read_dir(&cur)?
                .filter_map(std::result::Result::ok)
                .find(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case(part))
                .ok_or_else(|| Error::NotFound(path.to_string()))?;
            cur = hit.path();
        }
        Ok(cur)
    }

    fn walk(dir: &Path, prefix: &str, out: &mut Vec<String>) -> Result<()> {
        for e in std::fs::read_dir(dir)? {
            let e = e?;
            let path = format!("{prefix}{}", e.file_name().to_string_lossy());
            if e.file_type()?.is_dir() {
                Self::walk(&e.path(), &format!("{path}/"), out)?;
            } else {
                out.push(path);
            }
        }
        Ok(())
    }
}

impl Tree for DirTree {
    fn read(&mut self, path: &str) -> Result<Vec<u8>> {
        let p = self.resolve(path)?;
        Ok(std::fs::read(p)?)
    }

    fn files(&mut self) -> Result<Vec<String>> {
        let mut out = Vec::new();
        Self::walk(&self.root, "", &mut out)?;
        out.sort();
        Ok(out)
    }
}
