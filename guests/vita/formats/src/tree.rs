//! A Vita app tree: an extracted directory with `eboot.bin`,
//! `sce_sys/param.sfo` and `sce_module/`.

use std::path::{Component, Path, PathBuf};

use crate::error::{Error, Result};
use crate::sfo::Sfo;

/// The path of the app's `PARAM.SFO`.
pub const PARAM_SFO: &str = "sce_sys/param.sfo";
/// The path of the main executable.
pub const EBOOT_BIN: &str = "eboot.bin";
/// The folder of the app's own modules.
pub const MODULE_DIR: &str = "sce_module/";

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

/// An app over any readable tree.
#[derive(Clone, Debug)]
pub struct App<T: Tree> {
    tree: T,
}

impl App<DirTree> {
    /// An app rooted at an extracted directory.
    pub fn open(root: impl Into<PathBuf>) -> Self {
        Self::new(DirTree::new(root))
    }
}

impl<T: Tree> App<T> {
    /// An app over a tree.
    pub fn new(tree: T) -> Self {
        Self { tree }
    }

    /// The app's `PARAM.SFO`.
    ///
    /// # Errors
    ///
    /// The file is missing or not an SFO.
    pub fn param_sfo(&mut self) -> Result<Sfo> {
        Ok(Sfo::parse(&self.tree.read(PARAM_SFO)?)?)
    }

    /// The bytes of the main executable.
    ///
    /// # Errors
    ///
    /// The file is missing.
    pub fn boot_executable(&mut self) -> Result<Vec<u8>> {
        self.tree.read(EBOOT_BIN)
    }

    /// The paths of the files under `sce_module/`, sorted.
    ///
    /// # Errors
    ///
    /// The tree is unreadable.
    pub fn modules(&mut self) -> Result<Vec<String>> {
        let files = self.tree.files()?;
        Ok(files
            .into_iter()
            .filter(|f| {
                f.get(..MODULE_DIR.len())
                    .is_some_and(|p| p.eq_ignore_ascii_case(MODULE_DIR))
            })
            .collect())
    }

    /// The bytes of a file of the tree.
    ///
    /// # Errors
    ///
    /// The file is missing.
    pub fn read(&mut self, path: &str) -> Result<Vec<u8>> {
        self.tree.read(path)
    }
}
