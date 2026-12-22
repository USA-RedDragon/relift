use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

use super::{Math, device_file, table_file};

pub(super) struct Generation {
    pub dir: PathBuf,
    keep: bool,
}

impl Generation {
    pub fn new(root: &Path) -> io::Result<Self> {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        loop {
            let dir = root.join(format!(
                ".tables-{}-{}",
                relift_cache::process_id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            match fs::create_dir(&dir) {
                Ok(()) => return Ok(Self { dir, keep: false }),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
    }

    pub fn commit(mut self, root: &Path, math: Math, failed: String) -> io::Result<()> {
        let lock = relift_cache::lock_file(&root.join(".tables.lock"))?;
        lock.lock()?;
        let old = self.dir.join("previous");
        fs::create_dir(&old)?;
        let names = [
            table_file(math, "stamp"),
            failed,
            table_file(math, "rlspv"),
            table_file(math, "rlspi"),
            device_file(math),
        ];
        let mut saved = Vec::new();
        let mut installed = Vec::new();
        let mut publish = || -> io::Result<()> {
            for name in &names {
                let path = root.join(name);
                match fs::symlink_metadata(&path) {
                    Ok(m) if !m.is_file() => {
                        return Err(io::Error::new(
                            io::ErrorKind::InvalidData,
                            format!("not a table file: {}", path.display()),
                        ));
                    }
                    Ok(_) => {
                        fs::rename(path, old.join(name))?;
                        saved.push(name);
                    }
                    Err(e) if e.kind() == io::ErrorKind::NotFound => (),
                    Err(e) => return Err(e),
                }
            }
            for name in names.iter().rev() {
                let path = self.dir.join(name);
                if name == &names[4] && !path.try_exists()? {
                    continue;
                }
                fs::rename(path, root.join(name))?;
                installed.push(name);
            }
            Ok(())
        };
        if let Err(e) = publish() {
            self.keep = true;
            for name in installed {
                fs::remove_file(root.join(name))?;
            }
            for name in saved.into_iter().rev() {
                fs::rename(old.join(name), root.join(name))?;
            }
            self.keep = false;
            return Err(e);
        }
        Ok(())
    }
}

impl Drop for Generation {
    fn drop(&mut self) {
        if !self.keep {
            let _ = fs::remove_dir_all(&self.dir);
        }
    }
}
