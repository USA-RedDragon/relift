use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, Read};
use std::path::{Component, Path, PathBuf};

fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.into())
}

fn valid_name(name: &std::ffi::OsStr) -> bool {
    let bytes = name.as_encoded_bytes();
    !bytes.iter().any(|byte| matches!(byte, b'\\' | b':' | 0)) && host_name_valid(bytes)
}

#[cfg(windows)]
fn host_name_valid(name: &[u8]) -> bool {
    if name.last().is_some_and(|last| matches!(last, b'.' | b' ')) {
        return false;
    }
    let base = name.split(|&byte| byte == b'.').next().unwrap_or_default();
    let upper = base.to_ascii_uppercase();
    !matches!(upper.as_slice(), b"CON" | b"PRN" | b"AUX" | b"NUL")
        && !matches!(
            upper.as_slice(),
            [b'C', b'O', b'M', b'1'..=b'9'] | [b'L', b'P', b'T', b'1'..=b'9']
        )
}

#[cfg(not(windows))]
fn host_name_valid(_: &[u8]) -> bool {
    true
}

fn archive_path(path: &Path, strip: u32) -> io::Result<PathBuf> {
    if path.as_os_str().as_encoded_bytes().contains(&b'\\') {
        return Err(invalid(format!(
            "the archive has an entry that leaves the folder: {path:?}"
        )));
    }
    let mut out = PathBuf::new();
    let mut dropped = 0;
    for part in path.components() {
        match part {
            Component::CurDir => (),
            Component::Normal(name) if valid_name(name) => {
                if dropped < strip {
                    dropped += 1;
                } else {
                    out.push(name);
                }
            }
            _ => {
                return Err(invalid(format!(
                    "the archive has an entry that leaves the folder: {path:?}"
                )));
            }
        }
    }
    Ok(out)
}

fn safe_link(path: &Path, target: &Path) -> bool {
    let mut depth = path
        .parent()
        .map_or(0, |parent| parent.components().count());
    !target.as_os_str().is_empty()
        && target.components().all(|part| match part {
            Component::CurDir => true,
            Component::Normal(name) if valid_name(name) => {
                depth += 1;
                true
            }
            Component::ParentDir if depth > 0 => {
                depth -= 1;
                true
            }
            _ => false,
        })
}

#[cfg(unix)]
fn set_mode(path: &Path, mode: u32) -> io::Result<()> {
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(path, fs::Permissions::from_mode(mode & 0o777))
}

#[cfg(not(unix))]
fn set_mode(_: &Path, _: u32) -> io::Result<()> {
    Ok(())
}

#[cfg(unix)]
fn symlink(target: &Path, path: &Path) -> io::Result<()> {
    std::os::unix::fs::symlink(target, path)
}

#[cfg(windows)]
fn symlink(target: &Path, path: &Path) -> io::Result<()> {
    let full = path.with_file_name(target);
    if full.is_dir() {
        std::os::windows::fs::symlink_dir(target, path)
    } else {
        std::os::windows::fs::symlink_file(target, path)
    }
}

#[cfg(not(any(unix, windows)))]
fn symlink(_: &Path, _: &Path) -> io::Result<()> {
    Err(io::Error::new(
        io::ErrorKind::Unsupported,
        "archive symlinks are not supported on this host",
    ))
}

struct Extract {
    root: PathBuf,
    hardlinks: Vec<(PathBuf, PathBuf)>,
    symlinks: Vec<(PathBuf, PathBuf)>,
    modes: Vec<(PathBuf, u32)>,
}

impl Extract {
    fn new(root: &Path) -> io::Result<Self> {
        fs::create_dir_all(root)?;
        if !fs::symlink_metadata(root)?.is_dir() || fs::read_dir(root)?.next().is_some() {
            return Err(invalid(
                "the extraction folder must be a new, empty directory",
            ));
        }
        Ok(Self {
            root: root.canonicalize()?,
            hardlinks: Vec::new(),
            symlinks: Vec::new(),
            modes: Vec::new(),
        })
    }

    fn file(&self, path: &Path, mode: u32, reader: impl Read) -> io::Result<()> {
        let path = self.root.join(path);
        fs::create_dir_all(path.parent().unwrap())?;
        let mut out = relift_cache::StreamWriter::new(&path)?;
        relift_cache::copy_stream(reader, &mut out)?;
        out.finish()?;
        set_mode(&path, mode)
    }

    fn directory(&mut self, path: &Path, mode: u32) -> io::Result<()> {
        let path = self.root.join(path);
        fs::create_dir_all(&path)?;
        self.modes.push((path, mode));
        Ok(())
    }

    fn symlink(&mut self, path: PathBuf, target: PathBuf) -> io::Result<()> {
        if !safe_link(&path, &target) {
            return Err(invalid(format!(
                "{path:?}: a link that points out of the folder"
            )));
        }
        let path = self.root.join(path);
        fs::create_dir_all(path.parent().unwrap())?;
        self.symlinks.push((path, target));
        Ok(())
    }

    fn finish(mut self) -> io::Result<()> {
        while !self.hardlinks.is_empty() {
            let before = self.hardlinks.len();
            let mut waiting = Vec::new();
            for (path, target) in self.hardlinks {
                let dest = self.root.join(&path);
                match fs::hard_link(self.root.join(&target), &dest) {
                    Ok(()) => (),
                    Err(e) if e.kind() == io::ErrorKind::NotFound => waiting.push((path, target)),
                    Err(e) => return Err(e),
                }
            }
            if waiting.len() == before {
                return Err(invalid("archive hard link points to a missing file"));
            }
            self.hardlinks = waiting;
        }
        for (path, target) in &self.symlinks {
            symlink(target, path)?;
        }
        links_stay_inside(&self.root)?;
        self.modes
            .sort_by_key(|(path, _)| std::cmp::Reverse(path.components().count()));
        for (path, mode) in self.modes {
            set_mode(&path, mode)?;
        }
        Ok(())
    }
}

pub(crate) fn links_stay_inside(root: &Path) -> io::Result<()> {
    let root = root.canonicalize()?;
    let mut stack = vec![root.clone()];
    while let Some(dir) = stack.pop() {
        for entry in fs::read_dir(dir)? {
            let entry = entry?;
            let kind = entry.file_type()?;
            if kind.is_symlink() {
                let path = entry.path();
                let target = path.canonicalize().map_err(|_| {
                    invalid(format!(
                        "{}: a link that points nowhere inside the archive",
                        path.display()
                    ))
                })?;
                if !target.starts_with(&root) {
                    return Err(invalid(format!(
                        "{}: a link that points out of the folder",
                        path.display()
                    )));
                }
            } else if kind.is_dir() {
                stack.push(entry.path());
            }
        }
    }
    Ok(())
}

fn tar_reader(path: &Path) -> io::Result<Box<dyn Read>> {
    let mut reader = BufReader::new(File::open(path)?);
    match reader.fill_buf()? {
        [0x1f, 0x8b, ..] => Ok(Box::new(flate2::bufread::MultiGzDecoder::new(reader))),
        [0xfd, b'7', b'z', b'X', b'Z', 0, ..] => {
            Ok(Box::new(lzma_rust2::XzReader::new(reader, true)))
        }
        [b'B', b'Z', b'h', ..] => Ok(Box::new(bzip2::bufread::MultiBzDecoder::new(reader))),
        [0x28, 0xb5, 0x2f, 0xfd, ..] | [0x50..=0x5f, 0x2a, 0x4d, 0x18, ..] => {
            Ok(Box::new(zstd::Decoder::with_buffer(reader)?))
        }
        _ => Ok(Box::new(reader)),
    }
}

pub(crate) fn unpack_tar(file: &Path, into: &Path, strip: u32) -> io::Result<()> {
    let mut archive = tar::Archive::new(tar_reader(file)?);
    let mut extract = Extract::new(into)?;
    for entry in archive.entries()? {
        let entry = entry?;
        let kind = entry.header().entry_type();
        if kind.is_pax_global_extensions() {
            continue;
        }
        let path = archive_path(&entry.path()?, strip)?;
        if path.as_os_str().is_empty() {
            continue;
        }
        if kind.is_file() || kind.is_gnu_sparse() || kind.is_contiguous() {
            extract.file(&path, entry.header().mode()?, entry)?;
        } else if kind.is_dir() {
            extract.directory(&path, entry.header().mode()?)?;
        } else if kind.is_symlink() || kind.is_hard_link() {
            let target = entry
                .link_name()?
                .ok_or_else(|| invalid("archive link has no target"))?;
            if kind.is_symlink() {
                extract.symlink(path, target.into_owned())?;
            } else {
                let target = archive_path(&target, strip)?;
                fs::create_dir_all(extract.root.join(path.parent().unwrap()))?;
                extract.hardlinks.push((path, target));
            }
        } else {
            return Err(invalid(format!("unsupported tar entry at {path:?}")));
        }
    }
    relift_cache::copy_stream(archive.into_inner(), io::sink())?;
    extract.finish()
}

pub(crate) fn unpack_zip(file: &Path, into: &Path) -> io::Result<()> {
    let mut archive = zip::ZipArchive::new(File::open(file)?)?;
    let mut extract = Extract::new(into)?;
    for i in 0..archive.len() {
        let entry = archive.by_index(i)?;
        let path = archive_path(Path::new(entry.name()?.as_ref()), 0)?;
        if path.as_os_str().is_empty() {
            continue;
        }
        if entry.is_dir() {
            extract.directory(&path, entry.unix_mode().unwrap_or(0o755))?;
        } else if entry.is_symlink() {
            let mut target = String::new();
            entry.take(4097).read_to_string(&mut target)?;
            if target.len() > 4096 {
                return Err(invalid("archive symlink target is too long"));
            }
            extract.symlink(path, PathBuf::from(target))?;
        } else {
            extract.file(&path, entry.unix_mode().unwrap_or(0o644), entry)?;
        }
    }
    extract.finish()
}
