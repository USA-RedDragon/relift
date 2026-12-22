//! A Switch import is prepared out of view. An existing import is replaced
//! by one atomic pointer write, never by editing the selected revision.
use std::io::{self, ErrorKind};
use std::path::{Path, PathBuf};

const REVISIONS: &str = "import-revisions";
const POINTER: &str = "import.current";

fn sibling(out: &Path, name: &str) -> PathBuf {
    out.with_file_name(name)
}

fn valid_revision(name: &str) -> bool {
    name.strip_prefix("rev-")
        .is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit() || b == b'-'))
}

/// Resolve the published revision once. Never look for unpublished trees.
pub(super) fn current(out: PathBuf) -> io::Result<PathBuf> {
    if out.file_name().and_then(|n| n.to_str()) != Some("import") {
        return Ok(out);
    }
    match std::fs::read_to_string(sibling(&out, POINTER)) {
        Ok(name) if valid_revision(&name) => {
            let dir = sibling(&out, REVISIONS).join(name);
            if dir.symlink_metadata()?.is_dir() {
                Ok(dir)
            } else {
                Err(io::Error::new(
                    ErrorKind::InvalidData,
                    "import revision is not a directory",
                ))
            }
        }
        Ok(_) => Err(io::Error::new(
            ErrorKind::InvalidData,
            "invalid import revision pointer",
        )),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(out),
        Err(e) => Err(e),
    }
}

/// Keep publication work on the cache filesystem, but outside the project
/// slot until validation succeeds. An interrupted process may leave a stage or
/// a complete unreferenced revision; neither is visible to readers.
pub(super) struct Stage {
    path: PathBuf,
    key: String,
}

impl Stage {
    pub(super) fn new(cache: &Path) -> io::Result<Self> {
        let root = cache.join(".switch-import-staging");
        std::fs::create_dir_all(&root)?;
        let timestamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map_err(io::Error::other)?
            .as_nanos();
        for n in 0..100 {
            let key = format!("rev-{}-{timestamp}-{n}", std::process::id());
            let path = root.join(&key);
            match std::fs::create_dir(&path) {
                Ok(()) => return Ok(Self { path, key }),
                Err(e) if e.kind() == ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
        Err(io::Error::new(
            ErrorKind::AlreadyExists,
            "could not allocate an import stage",
        ))
    }

    pub(super) fn path(&self) -> &Path {
        &self.path
    }

    pub(super) fn publish(
        self,
        out: &Path,
        prepare_project: impl FnOnce(bool) -> io::Result<()>,
    ) -> io::Result<PathBuf> {
        self.commit(out, prepare_project, |_| {})
    }

    fn commit(
        self,
        out: &Path,
        prepare_project: impl FnOnce(bool) -> io::Result<()>,
        mut checkpoint: impl FnMut(&str),
    ) -> io::Result<PathBuf> {
        let parent = out
            .parent()
            .ok_or_else(|| io::Error::other("import has no parent"))?;
        std::fs::create_dir_all(parent)?;
        let _lock = if cfg!(target_os = "wasi") {
            None
        } else {
            let lock = relift_cache::lock_file(&parent.join(".switch-import.lock"))?;
            lock.lock()?;
            Some(lock)
        };
        let pointer = sibling(out, POINTER);
        let first = !out.try_exists()? && !pointer.try_exists()?;
        prepare_project(first)?;
        checkpoint("staged");
        if first {
            std::fs::rename(&self.path, out)?;
            checkpoint("committed");
            return Ok(out.to_owned());
        }
        let revisions = sibling(out, REVISIONS);
        std::fs::create_dir_all(&revisions)?;
        let ready = revisions.join(&self.key);
        std::fs::rename(&self.path, &ready)?;
        checkpoint("ready");
        relift_cache::write_if_changed(&pointer, self.key.as_bytes())?;
        checkpoint("committed");
        Ok(ready)
    }
}

impl Drop for Stage {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.path);
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use relift_switch_formats::{
        import::{Options, import},
        nup::UpdateSelect,
        romfs::Romfs,
        romfs_image,
    };
    use std::io::{BufRead as _, Write as _};

    fn options(new: bool) -> Options {
        Options {
            update: if new {
                UpdateSelect::None
            } else {
                UpdateSelect::Newest
            },
            ..Options::default()
        }
    }

    #[test]
    fn child_at_publication_boundary() {
        let (Some(root), Ok(stop)) = (
            std::env::var_os("RELIFT_IMPORT_TEST_ROOT").map(PathBuf::from),
            std::env::var("RELIFT_IMPORT_TEST_STOP"),
        ) else {
            return;
        };
        let stage = Stage::new(&root).unwrap();
        import(&root.join("dump"), stage.path(), &options(true)).unwrap();
        stage
            .commit(
                &root.join("game/import"),
                |_| Ok(()),
                |step| {
                    if step == stop {
                        writeln!(std::io::stderr(), "REACHED:{step}").unwrap();
                        loop {
                            std::thread::park();
                        }
                    }
                },
            )
            .unwrap();
    }

    #[test]
    fn killed_publisher_exposes_a_complete_old_or_new_import() {
        for stop in ["staged", "ready", "committed"] {
            let root = std::env::temp_dir()
                .join(format!("relift-import-kill-{}-{stop}", std::process::id()));
            std::fs::create_dir(&root).unwrap();
            let dump = root.join("dump");
            relift_switch_formats::synth::game()
                .write_tree(&dump)
                .unwrap();
            let dest = root.join("game/import");
            let stage = Stage::new(&root).unwrap();
            import(&dump, stage.path(), &options(false)).unwrap();
            stage.publish(&dest, |_| Ok(())).unwrap();
            let stage = Stage::new(&root).unwrap();
            import(&dump, stage.path(), &options(false)).unwrap();
            stage.publish(&dest, |_| Ok(())).unwrap();

            let mut child = relift_proc::command(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "import::snapshot::tests::child_at_publication_boundary",
                    "--test-threads=1",
                    "--nocapture",
                ])
                .env("RELIFT_IMPORT_TEST_ROOT", &root)
                .env("RELIFT_IMPORT_TEST_STOP", stop)
                .stderr(std::process::Stdio::piped())
                .spawn()
                .unwrap();
            let stderr = child.stderr.take().unwrap();
            let (send, receive) = std::sync::mpsc::channel();
            let reader = std::thread::spawn(move || {
                for line in std::io::BufReader::new(stderr)
                    .lines()
                    .map_while(Result::ok)
                {
                    if line.starts_with("REACHED:") {
                        let _ = send.send(line);
                        return;
                    }
                    eprintln!("{line}");
                }
            });
            let mark = receive.recv_timeout(std::time::Duration::from_secs(15));
            let _ = child.kill();
            assert!(!child.wait().unwrap().success());
            reader.join().unwrap();
            let mark = mark.unwrap_or_else(|err| panic!("publisher checkpoint {stop}: {err}"));
            assert_eq!(mark, format!("REACHED:{stop}"));

            let selected = current(dest).unwrap();
            let new = stop == "committed";
            let image = romfs_image::find(&selected).unwrap();
            let image = Romfs::open(romfs_image::open(image.path()).unwrap()).unwrap();
            let entry = image
                .files()
                .iter()
                .find(|f| f.path == "readme.txt")
                .unwrap();
            let mut contents = Vec::new();
            image.copy_file(entry, &mut contents).unwrap();
            assert_eq!(contents, if new { b"version 0" } else { b"version 2" });
            assert_eq!(import(&dump, &selected, &options(new)).unwrap().written, 0);
            std::fs::remove_dir_all(root).unwrap();
        }
    }
}
