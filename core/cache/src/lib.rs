//! The content-addressed store and its stage keys, and the one place that
//! writes files.
//!
//! `clippy.toml` disallows `std::fs::write`, `File::create`,
//! `OpenOptions::open`, `fs::copy` and `io::copy` everywhere else, so every
//! file relift produces goes through [`write_if_changed`] or the streaming
//! [`StreamWriter`] beside it, and an unchanged output keeps its mtime. Both
//! open files for writing through one private funnel function.

use std::fs::{self, File};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Component, Path, PathBuf};

fn canonical_directory(path: &Path) -> io::Result<PathBuf> {
    let path = fs::canonicalize(path)?;
    if !fs::metadata(&path)?.is_dir() {
        return Err(io::ErrorKind::NotADirectory.into());
    }
    Ok(path)
}

pub fn directory_identity(path: &Path) -> io::Result<PathBuf> {
    let path = std::path::absolute(path)?;
    match canonical_directory(&path) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        result => return result,
    }

    let mut resolved = PathBuf::new();
    let mut missing = 0usize;
    for component in path.components() {
        match component {
            Component::Prefix(_) | Component::RootDir => resolved.push(component),
            Component::CurDir => {}
            Component::ParentDir => {
                resolved.pop();
                missing = missing.saturating_sub(1);
            }
            Component::Normal(name) => {
                resolved.push(name);
                if missing > 0 {
                    missing += 1;
                    continue;
                }
                match fs::symlink_metadata(&resolved) {
                    Ok(_) => resolved = canonical_directory(&resolved)?,
                    Err(error) if error.kind() == io::ErrorKind::NotFound => missing = 1,
                    Err(error) => return Err(error),
                }
            }
        }
    }
    Ok(resolved)
}

/// Open `path` for writing, creating it when missing, and emptying it when
/// `truncate`. Callers pass a path no other name shares, or a lock file.
/// The one function that opts out of the clippy funnel.
#[expect(
    clippy::disallowed_methods,
    reason = "the funnel clippy.toml points every other writer at"
)]
fn open_for_write(path: &Path, truncate: bool) -> io::Result<File> {
    std::fs::OpenOptions::new()
        .write(true)
        .create(true)
        .truncate(truncate)
        .open(path)
}

/// Open `path` for writing, creating or truncating it.
fn create(path: &Path) -> io::Result<File> {
    open_for_write(path, true)
}

/// Opens the lock file `path` for a `File::lock`, creating it empty when it
/// is missing. Every process that opens it gets the same file: it is
/// created in place, never renamed in as [`write_if_changed`] does, where
/// two processes that both found it missing each renamed in a file of their
/// own and each locked a different one (two builds then ran in one shared
/// runtime directory at once, and one's ninja removed the other's response
/// file).
///
/// # Errors
///
/// Any error creating or opening the file.
pub fn lock_file(path: &Path) -> io::Result<File> {
    open_for_write(path, false)
}

/// Open an incomplete download at its verified resume offset, discarding any
/// trailing bytes. Unlike a published cache entry, the partial file must grow
/// in place across restarts. The caller owns its path exclusively.
///
/// # Errors
/// Returns an error if the directory or file cannot be opened or resized,
/// or if the file is shorter than the prefix the caller expects.
pub fn resume_partial(path: &Path, start: u64) -> io::Result<File> {
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)?;
    }
    let mut file = open_for_write(path, false)?;
    if file.metadata()?.len() < start {
        return Err(io::Error::new(
            io::ErrorKind::UnexpectedEof,
            "short partial download",
        ));
    }
    file.set_len(start)?;
    file.seek(SeekFrom::Start(start))?;
    Ok(file)
}

/// Transfer bytes between already-open streams, without opening or replacing a file.
///
/// Callers can use [`Read::take`] to bound the transfer or [`io::sink`] to discard it.
/// Files relift creates still go through [`write_if_changed`] or [`StreamWriter`].
///
/// # Errors
/// Any read or write failure other than an interrupted read, which is retried.
pub fn copy_stream(mut from: impl Read, mut to: impl Write) -> io::Result<()> {
    let mut buffer = [0; 8192];
    loop {
        match from.read(&mut buffer) {
            Ok(0) => return Ok(()),
            Ok(n) => to.write_all(&buffer[..n])?,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
}

/// Write `bytes` to `path` unless the file already holds exactly them.
/// Returns whether the file was written.
///
/// # Errors
///
/// Any error reading the old file (other than it not existing) or writing
/// the new one.
pub fn write_if_changed(path: &Path, bytes: &[u8]) -> io::Result<bool> {
    match std::fs::read(path) {
        Ok(old) if old == bytes => return Ok(false),
        Ok(_) => {}
        Err(e) if e.kind() == io::ErrorKind::NotFound => {}
        Err(e) => return Err(e),
    }
    let tmp = temp_beside(path)?;
    let mut file = create_fresh(&tmp)?;
    file.write_all(bytes)?;
    file.flush()?;
    drop(file);
    std::fs::rename(&tmp, path)?;
    Ok(true)
}

fn temp_beside(path: &Path) -> io::Result<PathBuf> {
    let mut name = path
        .file_name()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "path has no file name"))?
        .to_os_string();
    // One name per process and call: two builds that write the same file at
    // once (a shared cache entry) each rename their own temporary file in,
    // where one shared name let one remove the other's before its rename.
    static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let n = NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    name.push(format!(".relift-tmp-{}-{n}", process_id()));
    Ok(path.with_file_name(name))
}

/// This process's id for temporary names. A WebAssembly program is the only
/// process of its instance and has no id, so the name is made from the
/// counter alone there.
pub fn process_id() -> u32 {
    #[cfg(target_os = "wasi")]
    {
        0
    }
    #[cfg(not(target_os = "wasi"))]
    {
        std::process::id()
    }
}

/// Opens a new file at `path`, first removing what is there, so a stale
/// temporary file that another copy of a hard-linked cache shares is never
/// written through.
fn create_fresh(path: &Path) -> io::Result<File> {
    match std::fs::remove_file(path) {
        Ok(()) => {}
        Err(e) if e.kind() == io::ErrorKind::NotFound => {}
        Err(e) => return Err(e),
    }
    create(path)
}

/// Makes the tree `to` hold the files of `from` that `keep` accepts (by
/// path relative to `from`), writing only files whose bytes differ, so a
/// file that did not change keeps its mtime, and removing files of `to`
/// that `from` no longer has. Returns how many files were written.
///
/// # Errors
///
/// Any error reading `from` or writing `to`.
pub fn sync_tree(from: &Path, to: &Path, keep: &dyn Fn(&Path) -> bool) -> io::Result<usize> {
    sync_tree_preserving(from, to, &[], &|path, _| keep(path))
}

/// Makes `to` hold the regular files and directories of `from` that `keep`
/// accepts by relative path and type, without following links. Writes only
/// changed files, preserves other mtimes, and drops entries no longer wanted.
/// `generated` lists top-level names reserved for regular output files, not
/// copied or removed by synchronization. Returns the number of files written.
///
/// # Errors
///
/// Any error reading `from` or writing `to`, or an output link where a kept
/// file or directory should be.
pub fn sync_tree_preserving(
    from: &Path,
    to: &Path,
    generated: &[&str],
    keep: &dyn Fn(&Path, std::fs::FileType) -> bool,
) -> io::Result<usize> {
    if !std::fs::symlink_metadata(from)?.is_dir() {
        return Err(io::Error::new(
            io::ErrorKind::NotADirectory,
            "source must be a real directory",
        ));
    }
    sync_dir(from, to, Path::new(""), generated, keep)
}

fn reject_output_link(path: &Path) -> io::Result<()> {
    match std::fs::symlink_metadata(path) {
        Ok(m) if m.is_symlink() => Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("{}: refusing to follow a staging symlink", path.display()),
        )),
        Ok(_) => Ok(()),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(e),
    }
}

fn sync_dir(
    from: &Path,
    to: &Path,
    rel: &Path,
    generated: &[&str],
    keep: &dyn Fn(&Path, std::fs::FileType) -> bool,
) -> io::Result<usize> {
    reject_output_link(to)?;
    std::fs::create_dir_all(to)?;
    let mut wanted = std::collections::BTreeSet::new();
    let mut written = 0;
    for e in std::fs::read_dir(from)? {
        let e = e?;
        let name = e.file_name();
        let rel = rel.join(&name);
        let kind = e.file_type()?;
        if generated.iter().any(|p| name == *p) || !keep(&rel, kind) {
            continue;
        }
        let out = to.join(&name);
        if kind.is_dir() {
            written += sync_dir(&e.path(), &out, &rel, &[], keep)?;
        } else if kind.is_file() {
            reject_output_link(&out)?;
            written += usize::from(write_if_changed(&out, &std::fs::read(e.path())?)?);
        } else {
            continue;
        }
        wanted.insert(name);
    }
    for e in std::fs::read_dir(to)? {
        let e = e?;
        let name = e.file_name();
        if generated.iter().any(|p| name == *p) {
            if !e.file_type()?.is_file() {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidInput,
                    format!("{}: expected a regular generated file", e.path().display()),
                ));
            }
        } else if !wanted.contains(&name) {
            if e.file_type()?.is_dir() {
                std::fs::remove_dir_all(e.path())?;
            } else {
                std::fs::remove_file(e.path())?;
            }
        }
    }
    Ok(written)
}

/// Where a [`StreamWriter`] stands.
enum State {
    /// Every byte so far equals the old file's; nothing is written yet.
    Matching { old: File, matched: u64 },
    /// The output differs (or there was no old file): bytes go to a
    /// temporary file that replaces the target on [`StreamWriter::finish`].
    Writing { tmp: File },
}

/// A write-if-changed writer for outputs too large to hold in memory.
///
/// While the stream equals the existing file it only reads and compares; at
/// the first difference it starts a temporary file beside the target, copies
/// the equal prefix into it and goes on writing. [`StreamWriter::finish`]
/// renames the temporary file over the target, or leaves an unchanged target
/// (and its mtime) alone. Dropping the writer without `finish` leaves the
/// target as it was.
pub struct StreamWriter {
    path: PathBuf,
    tmp_path: PathBuf,
    state: State,
    scratch: Vec<u8>,
}

impl StreamWriter {
    /// Start writing `path`.
    ///
    /// # Errors
    ///
    /// Opening the old file failed for a reason other than it not existing,
    /// or the temporary file could not be created.
    pub fn new(path: &Path) -> io::Result<StreamWriter> {
        let tmp_path = temp_beside(path)?;
        let state = match File::open(path) {
            Ok(old) if old.metadata()?.is_file() => State::Matching { old, matched: 0 },
            Ok(_) => {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidInput,
                    format!("{} is not a file", path.display()),
                ));
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => State::Writing {
                tmp: create_fresh(&tmp_path)?,
            },
            Err(e) => return Err(e),
        };
        Ok(StreamWriter {
            path: path.to_path_buf(),
            tmp_path,
            state,
            scratch: Vec::new(),
        })
    }

    /// Leave matching mode: copy the matched prefix of the old file into a
    /// new temporary file.
    fn diverge(&mut self) -> io::Result<()> {
        if let State::Matching { old, matched } = &mut self.state {
            let mut tmp = create_fresh(&self.tmp_path)?;
            old.seek(SeekFrom::Start(0))?;
            let mut left = *matched;
            let mut buf = vec![0u8; 1 << 20];
            while left > 0 {
                let n = usize::try_from(left.min(buf.len() as u64)).unwrap_or(buf.len());
                old.read_exact(&mut buf[..n])?;
                tmp.write_all(&buf[..n])?;
                left -= n as u64;
            }
            self.state = State::Writing { tmp };
        }
        Ok(())
    }

    /// Finish the stream. Returns whether the target was (re)written.
    ///
    /// # Errors
    ///
    /// Reading the old file, writing or renaming the new one failed.
    pub fn finish(mut self) -> io::Result<bool> {
        if let State::Matching { old, .. } = &mut self.state {
            let mut probe = [0u8; 1];
            if old.read(&mut probe)? == 0 {
                return Ok(false);
            }
            self.diverge()?;
        }
        if let State::Writing { tmp } = &mut self.state {
            tmp.flush()?;
        }
        std::fs::rename(&self.tmp_path, &self.path)?;
        Ok(true)
    }
}

impl Write for StreamWriter {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        if let State::Matching { old, matched } = &mut self.state {
            self.scratch.resize(buf.len(), 0);
            let mut got = 0;
            while got < buf.len() {
                let n = old.read(&mut self.scratch[got..])?;
                if n == 0 {
                    break;
                }
                got += n;
            }
            if got == buf.len() && self.scratch[..] == buf[..] {
                *matched += buf.len() as u64;
                return Ok(buf.len());
            }
            self.diverge()?;
        }
        match &mut self.state {
            State::Writing { tmp } => tmp.write_all(buf).map(|()| buf.len()),
            State::Matching { .. } => Err(io::Error::other("stream writer did not diverge")),
        }
    }

    fn flush(&mut self) -> io::Result<()> {
        match &mut self.state {
            State::Writing { tmp } => tmp.flush(),
            State::Matching { .. } => Ok(()),
        }
    }
}

#[cfg(test)]
mod temp_name_tests {
    use super::*;

    #[test]
    fn two_temporary_names_beside_one_file_differ() {
        let p = Path::new("/x/y.bin");
        let (a, b) = (
            temp_beside(p).expect("a name"),
            temp_beside(p).expect("a name"),
        );
        assert_ne!(a, b);
        assert_eq!(a.parent(), p.parent());
        assert!(
            a.file_name()
                .is_some_and(|n| n.to_string_lossy().starts_with("y.bin.relift-tmp-"))
        );
    }
}
