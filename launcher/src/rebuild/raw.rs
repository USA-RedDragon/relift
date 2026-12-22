//! Track Switch dump inputs, not the project or cache beside them.
use super::Stamp;
use sha2::{Digest, Sha256};
use std::{
    collections::VecDeque,
    fs,
    io::{self, Read},
    path::{Path, PathBuf},
    sync::Mutex,
};

const PREFIX: &str = "switch-tree-v1:";

pub(super) fn is_inventory(game: &Stamp) -> bool {
    game.hash.as_deref().is_some_and(|h| h.starts_with(PREFIX))
}

pub(super) fn stamp(guest: &str, root: &Path) -> io::Result<Stamp> {
    if guest != "switch" || !root.metadata()?.is_dir() {
        return Stamp::new(root);
    }
    inventory(root, false)
}

fn inventory(root: &Path, full: bool) -> io::Result<Stamp> {
    let mut inventory = Inventory {
        full,
        buffer: vec![0; 64 << 10],
        root,
        hash: Sha256::new(),
        bytes_left: 1 << 20,
        files_left: 128,
    };
    inventory.dump()?;
    let digest: String = inventory
        .hash
        .finalize()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    Ok(Stamp {
        path: std::path::absolute(root)?,
        size: 0,
        modified: None,
        hash: Some(format!("{PREFIX}{digest}")),
        imported: None,
    })
}

pub(super) enum Check {
    Quick,
    Scan,
    Capture,
}

// A reopened project loads a fresh receipt on the caller thread. Share only
// worker-verified versions, never hold the lock during IO or reuse at capture.
struct Verified {
    version: Stamp,
    content: String,
    checked: web_time::Instant,
}
static VERIFIED: Mutex<VecDeque<Verified>> = Mutex::new(VecDeque::new());

pub(super) fn compare(
    guest: &str,
    game: &Stamp,
    baseline: Option<&str>,
    check: Check,
) -> io::Result<Option<(Stamp, String)>> {
    let changed = || io::Error::other("Game changed after review. Review the new source.");
    let now = match stamp(guest, &game.path) {
        Ok(now) => now,
        Err(_) if !is_inventory(game) => return Ok(None),
        Err(_) => return Err(changed()),
    };
    if !is_inventory(game) || !is_inventory(&now) {
        return if &now == game {
            Ok(None)
        } else {
            Err(changed())
        };
    }
    // Reviewed drafts and v1 receipts without a byte baseline stay strict.
    if baseline.is_none() && &now != game {
        return Err(changed());
    }
    if !matches!(check, Check::Capture) {
        if &now == game && (cfg!(unix) || baseline.is_none()) {
            return Ok(None);
        }
        if let Some(hit) = VERIFIED
            .lock()
            .unwrap()
            .iter()
            .find(|v| v.version == now && v.checked.elapsed().as_secs() < 60)
        {
            return if Some(hit.content.as_str()) == baseline {
                Ok(None)
            } else {
                Err(changed())
            };
        }
        if matches!(check, Check::Quick) {
            return if &now == game {
                Ok(None)
            } else {
                Err(changed())
            };
        }
    }
    let content = inventory(&game.path, true)?.hash.expect("dump digest");
    if stamp(guest, &game.path)? != now {
        return Err(changed());
    }
    let mut cache = VERIFIED.lock().unwrap();
    cache.retain(|v| v.version.path != now.path);
    cache.truncate(127);
    cache.push_front(Verified {
        version: now.clone(),
        content: content.clone(),
        checked: web_time::Instant::now(),
    });
    if baseline.is_some_and(|old| old != content) {
        return Err(changed());
    }
    Ok(Some((now, content)))
}

fn is_dir(path: &Path) -> io::Result<bool> {
    Ok(path.try_exists()? && path.metadata()?.is_dir())
}

fn entries(dir: &Path) -> io::Result<Vec<PathBuf>> {
    let mut paths = dir
        .read_dir()?
        .map(|e| e.map(|e| e.path()))
        .collect::<io::Result<Vec<_>>>()?;
    paths.sort();
    Ok(paths)
}

#[cfg(not(target_arch = "wasm32"))]
fn file_modified_nanos(meta: &fs::Metadata) -> io::Result<i128> {
    Ok(
        match meta.modified()?.duration_since(web_time::UNIX_EPOCH) {
            Ok(d) => d.as_nanos() as i128,
            Err(e) => -(e.duration().as_nanos() as i128),
        },
    )
}

#[cfg(target_arch = "wasm32")]
fn file_modified_nanos(_: &fs::Metadata) -> io::Result<i128> {
    Err(io::ErrorKind::Unsupported.into())
}

struct Inventory<'a> {
    full: bool,
    buffer: Vec<u8>,
    root: &'a Path,
    hash: Sha256,
    bytes_left: u64,
    files_left: usize,
}

impl Inventory<'_> {
    // Mirror switch/formats import_tree with the launcher's default Newest.
    // Only that update can override base; older updates never fill gaps.
    fn dump(&mut self) -> io::Result<()> {
        let base = self.root.join("base");
        let updates = self.root.join("updates");
        let has_updates = is_dir(&updates)?;
        if !has_updates && !is_dir(&base)? {
            return self.layer(self.root, None);
        }
        let mut newest = None;
        if has_updates {
            for path in entries(&updates)? {
                if !path.metadata()?.is_dir() {
                    continue;
                }
                let version = path
                    .file_name()
                    .and_then(|n| n.to_str())
                    .and_then(|n| n.parse::<u32>().ok())
                    .ok_or_else(|| {
                        io::Error::other(format!("Invalid update version: {}", path.display()))
                    })?;
                if newest.as_ref().is_none_or(|(v, _)| version >= *v) {
                    newest = Some((version, path));
                }
            }
        }
        let update = newest.as_ref().map(|(_, dir)| dir.as_path());
        if let Some(dir) = update {
            self.name(dir);
        }
        self.layer(&base, update)?;
        let dlc = self.root.join("dlc");
        if is_dir(&dlc)? {
            for title in entries(&dlc)? {
                let valid = title
                    .file_name()
                    .and_then(|n| n.to_str())
                    .is_some_and(|n| n.len() == 16 && u64::from_str_radix(n, 16).is_ok());
                if valid && is_dir(&title)? {
                    for index in entries(&title)? {
                        let dir = index.join("romfs");
                        if index.metadata()?.is_dir() && is_dir(&dir)? {
                            self.tree(&dir, false, 0)?;
                        }
                    }
                }
            }
        }
        Ok(())
    }

    fn name(&mut self, path: &Path) {
        let relative = path.strip_prefix(self.root).expect("inventory under root");
        self.hash.update(relative.as_os_str().as_encoded_bytes());
        self.hash.update([0]);
    }

    fn file(&mut self, path: &Path, meta: &fs::Metadata) -> io::Result<()> {
        self.hash.update(b"file");
        self.name(path);
        self.hash.update(meta.len().to_le_bytes());
        // Review runs on the UI thread. Bound reads across the entire dump,
        // not per file. For bulk data track file versions, never root mtime.
        if self.full || (meta.len() <= self.bytes_left && self.files_left > 0) {
            if !self.full {
                self.bytes_left -= meta.len();
                self.files_left -= 1;
            }
            self.hash.update(b"c");
            let mut remaining = meta.len();
            if remaining > 0 {
                let mut file = fs::File::open(path)?;
                while remaining > 0 {
                    let n = remaining.min(self.buffer.len() as u64) as usize;
                    file.read_exact(&mut self.buffer[..n])?;
                    self.hash.update(&self.buffer[..n]);
                    remaining -= n as u64;
                }
            }
        } else {
            self.hash.update(b"m");
            self.hash.update(file_modified_nanos(meta)?.to_le_bytes());
            #[cfg(unix)]
            {
                use std::os::unix::fs::MetadataExt;
                self.hash.update(meta.dev().to_le_bytes());
                self.hash.update(meta.ino().to_le_bytes());
                self.hash.update(meta.ctime().to_le_bytes());
                self.hash.update(meta.ctime_nsec().to_le_bytes());
            }
        }
        Ok(())
    }

    fn tree(&mut self, dir: &Path, exefs: bool, depth: usize) -> io::Result<()> {
        if depth > 128 {
            return Err(io::Error::other("Dump folders are nested too deeply."));
        }
        self.hash.update(b"dir");
        self.name(dir);
        for path in entries(dir)? {
            if exefs
                && path
                    .file_name()
                    .is_some_and(|n| n.as_encoded_bytes().starts_with(b"."))
            {
                continue;
            }
            let meta = path.metadata()?;
            if meta.is_file() {
                self.file(&path, &meta)?;
            } else if !exefs && meta.is_dir() {
                self.tree(&path, false, depth + 1)?;
            }
        }
        Ok(())
    }

    fn layer(&mut self, base: &Path, update: Option<&Path>) -> io::Result<()> {
        for name in ["exefs", "romfs", "control.nacp", "icon.jpg"] {
            for layer in update.into_iter().chain([base]) {
                let path = layer.join(name);
                if !path.try_exists()? {
                    continue;
                }
                let meta = path.metadata()?;
                if matches!(name, "exefs" | "romfs") && meta.is_dir() {
                    self.tree(&path, name == "exefs", 0)?;
                } else if matches!(name, "control.nacp" | "icon.jpg") && meta.is_file() {
                    self.file(&path, &meta)?;
                } else {
                    continue;
                }
                break;
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use crate::rebuild::Inputs;
    use std::{fs, io, path::Path};

    fn review(root: &Path) -> io::Result<Inputs> {
        Inputs::new(root, "switch", Some(root), None, vec![])
    }

    #[test]
    fn newest_update_falls_back_per_input_and_includes_dlc() -> io::Result<()> {
        let temp = tempfile::tempdir()?;
        let root = temp.path();
        let selected = [
            "updates/10/exefs/main",
            "base/romfs/file",
            "base/control.nacp",
            "updates/10/icon.jpg",
            "dlc/0100123456781001/0/romfs/data",
        ];
        let ignored = [
            "base/exefs/main",
            "base/icon.jpg",
            "updates/9/romfs/file",
            "updates/10/exefs/.hidden",
            "updates/10/exefs/sub/file",
            "dlc/invalid/0/romfs/data",
        ];
        for name in selected.into_iter().chain(ignored) {
            let path = root.join(name);
            fs::create_dir_all(path.parent().unwrap())?;
            crate::fixture_file(path, b"old")?;
        }
        let inputs = review(root)?;
        for name in ignored {
            crate::fixture_file(root.join(name), b"new")?;
            assert_eq!(inputs.update(), None, "{name}");
        }
        for name in selected {
            let before = review(root)?;
            crate::fixture_file(root.join(name), b"new")?;
            assert_eq!(before.update(), Some(root), "{name}");
        }
        let before = review(root)?;
        fs::remove_dir_all(root.join("dlc"))?;
        assert_eq!(before.update(), Some(root));
        let before = review(root)?;
        fs::rename(root.join("updates/10"), root.join("updates/11"))?;
        assert_eq!(before.update(), Some(root));
        Ok(())
    }

    #[cfg(unix)]
    #[test]
    fn bulk_data_uses_file_versions_even_for_pre_epoch_dates() -> io::Result<()> {
        use std::time::{Duration, UNIX_EPOCH};
        let temp = tempfile::tempdir()?;
        let root = temp.path();
        fs::create_dir(root.join("exefs"))?;
        fs::create_dir(root.join("romfs"))?;
        let data = root.join("romfs/data");
        crate::fixture_file(&data, vec![1; (1 << 20) + 1])?;
        let file = fs::File::open(data)?;
        file.set_modified(UNIX_EPOCH - Duration::from_secs(60))?;
        assert_eq!(
            super::file_modified_nanos(&file.metadata()?)?,
            -60_000_000_000
        );
        let before = review(root)?;
        assert_eq!(before.update(), None);
        file.set_modified(UNIX_EPOCH + Duration::from_secs(60))?;
        assert_eq!(
            super::file_modified_nanos(&file.metadata()?)?,
            60_000_000_000
        );
        assert_eq!(before.update(), Some(root));
        Ok(())
    }

    #[test]
    fn worker_recognizes_restored_bulk_content_without_trusting_stale_bytes() -> io::Result<()> {
        use crate::rebuild::{load, OriginalScan, Receipt};
        use std::io::{Seek, SeekFrom, Write};

        let temp = tempfile::tempdir()?;
        let root = temp.path();
        let cli = root.join("cli");
        crate::fixture_file(&cli, b"v1")?;
        crate::fixture_file(root.join("relift.toml"), b"[game]\nguest='switch'\n")?;
        fs::create_dir_all(root.join("base/romfs"))?;
        fs::create_dir_all(root.join("dlc/0100123456781001/0/romfs"))?;
        for i in 0..128 {
            crate::fixture_file(root.join(format!("base/romfs/{i:03}")), b"")?;
        }
        let files = [
            ("base/romfs/big", (1 << 20) + 1),
            ("base/romfs/late", 4),
            ("dlc/0100123456781001/0/romfs/data", 4),
        ];
        let mut open = Vec::new();
        for (name, len) in files {
            let file = fs::File::create_new(root.join(name))?;
            file.set_len(len)?;
            open.push((name, file));
        }
        Receipt::capture(&cli, root, review(root)?)?.publish(root)?;
        let built = load(root)?.unwrap();
        let mut scan = OriginalScan::default();
        for (name, mut file) in open {
            let modified = file.metadata()?.modified()?;
            let mut replace = |byte| -> io::Result<()> {
                file.seek(SeekFrom::End(-1))?;
                file.write_all(&[byte])?;
                #[cfg(unix)]
                file.set_modified(modified)?;
                #[cfg(not(unix))]
                file.set_modified(
                    modified + std::time::Duration::from_secs(60 * (1 + byte as u64)),
                )?;
                Ok(())
            };
            replace(1)?;
            assert_eq!(
                built.scan_reasons(&cli, root, None, &mut scan)?,
                ["Game updated"],
                "{name}"
            );
            assert_eq!(built.inputs.update(), Some(root));
            assert!(Receipt::capture(&cli, root, built.inputs.clone()).is_err());
            replace(0)?;
            assert!(
                built.scan_reasons(&cli, root, None, &mut scan)?.is_empty(),
                "{name}"
            );
            assert_eq!(load(root)?.unwrap().inputs.update(), None, "{name}");
            assert!(built.reasons(&cli, root, None)?.is_empty());
            let refreshed = Receipt::capture(&cli, root, built.inputs.clone())?;
            assert_eq!(refreshed.inputs.game, review(root)?.game);
        }
        Ok(())
    }

    #[test]
    fn bare_tracks_nested_data_but_not_project_outputs() -> io::Result<()> {
        let temp = tempfile::tempdir()?;
        let root = temp.path();
        fs::create_dir(root.join("exefs"))?;
        fs::create_dir_all(root.join("romfs/data"))?;
        let file = root.join("romfs/data/file");
        crate::fixture_file(&file, b"kept")?;
        let inputs = review(root)?;
        fs::create_dir_all(root.join("project/build/host"))?;
        crate::fixture_file(root.join("project/build/host/out"), b"out")?;
        fs::create_dir_all(root.join("dlc/0100123456781001/0/romfs"))?;
        assert_eq!(inputs.update(), None);
        crate::fixture_file(&file, b"EDIT")?;
        assert_eq!(inputs.update(), Some(root));
        let edited = review(root)?;
        fs::remove_file(file)?;
        assert_eq!(edited.update(), Some(root));
        Ok(())
    }
}
