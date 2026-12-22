//! Random-access byte sources the readers layer over each other: a file, a
//! buffer, a window into another storage.

use std::fs::File;
use std::path::Path;
use std::sync::Arc;

use crate::error::{Error, Result};

/// A fixed-size byte source read at offsets.
pub trait Storage: Send + Sync {
    /// The size in bytes.
    fn size(&self) -> u64;

    /// Fill `buf` from `offset`.
    ///
    /// # Errors
    ///
    /// The range runs past [`Storage::size`], or a lower layer fails.
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()>;
}

/// A shared storage, the currency between layers.
pub type Shared = Arc<dyn Storage>;

/// Check that `offset..offset+len` lies in `size`.
pub(crate) fn check_range(offset: u64, len: usize, size: u64, what: &str) -> Result<()> {
    match offset.checked_add(len as u64) {
        Some(end) if end <= size => Ok(()),
        _ => Err(Error::Format(format!(
            "{what}: read of {len:#x} bytes at {offset:#x} past the end ({size:#x})"
        ))),
    }
}

/// Read `len` bytes at `offset` into a new buffer.
///
/// # Errors
///
/// As [`Storage::read_at`].
pub fn read_vec(s: &dyn Storage, offset: u64, len: u64) -> Result<Vec<u8>> {
    let len = usize::try_from(len)
        .map_err(|_| Error::Format(format!("read of {len:#x} bytes does not fit in memory")))?;
    check_range(offset, len, s.size(), "storage")?;
    let mut v = crate::bytes::buffer(len, "storage")?;
    s.read_at(offset, &mut v)?;
    Ok(v)
}

/// Read a whole storage into memory.
///
/// # Errors
///
/// As [`Storage::read_at`].
pub fn read_all(s: &dyn Storage) -> Result<Vec<u8>> {
    read_vec(s, 0, s.size())
}

/// Fill `buf` from `file` at `offset` without moving a shared cursor, so
/// several threads read one file at once.
///
/// # Errors
///
/// The read fails or the file ends first.
pub fn read_exact_at(file: &File, offset: u64, buf: &mut [u8]) -> std::io::Result<()> {
    let mut done = 0;
    while done < buf.len() {
        let n = read_some_at(file, &mut buf[done..], offset + done as u64)?;
        if n == 0 {
            return Err(std::io::ErrorKind::UnexpectedEof.into());
        }
        done += n;
    }
    Ok(())
}

/// One positional read: `pread` or `ReadFile` with an offset. WebAssembly
/// has one thread and std's WASI positional read is unstable, so there the
/// shared cursor moves (seek, then read).
fn read_some_at(file: &File, buf: &mut [u8], offset: u64) -> std::io::Result<usize> {
    #[cfg(unix)]
    {
        std::os::unix::fs::FileExt::read_at(file, buf, offset)
    }
    #[cfg(windows)]
    {
        std::os::windows::fs::FileExt::seek_read(file, buf, offset)
    }
    #[cfg(not(any(unix, windows)))]
    {
        use std::io::{Read, Seek, SeekFrom};
        let mut file = file;
        file.seek(SeekFrom::Start(offset))?;
        file.read(buf)
    }
}

/// A file opened for reading.
pub struct FileStorage {
    file: File,
    size: u64,
    name: String,
}

impl FileStorage {
    /// Open `path`.
    ///
    /// # Errors
    ///
    /// The file cannot be opened.
    pub fn open(path: &Path) -> Result<FileStorage> {
        let file = File::open(path).map_err(|e| {
            Error::Io(std::io::Error::new(
                e.kind(),
                format!("{}: {e}", path.display()),
            ))
        })?;
        let size = file.metadata()?.len();
        Ok(FileStorage {
            file,
            size,
            name: path.display().to_string(),
        })
    }
}

impl Storage for FileStorage {
    fn size(&self) -> u64 {
        self.size
    }

    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()> {
        check_range(offset, buf.len(), self.size, &self.name)?;
        read_exact_at(&self.file, offset, buf)?;
        Ok(())
    }
}

/// Bytes in memory.
pub struct MemStorage(pub Vec<u8>);

impl Storage for MemStorage {
    fn size(&self) -> u64 {
        self.0.len() as u64
    }

    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()> {
        check_range(offset, buf.len(), self.size(), "memory")?;
        let start = usize::try_from(offset).unwrap_or(usize::MAX);
        buf.copy_from_slice(&self.0[start..start + buf.len()]);
        Ok(())
    }
}

/// `size` zero bytes, standing in for a base section an update patches
/// from nothing.
pub struct ZeroStorage(pub u64);

impl Storage for ZeroStorage {
    fn size(&self) -> u64 {
        self.0
    }

    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()> {
        check_range(offset, buf.len(), self.0, "zero storage")?;
        buf.fill(0);
        Ok(())
    }
}

/// A window `offset..offset+size` into another storage.
pub struct SubStorage {
    base: Shared,
    offset: u64,
    size: u64,
}

impl SubStorage {
    /// The window, checked against the base's size.
    ///
    /// # Errors
    ///
    /// The window runs past the base.
    pub fn new(base: Shared, offset: u64, size: u64) -> Result<SubStorage> {
        match offset.checked_add(size) {
            Some(end) if end <= base.size() => Ok(SubStorage { base, offset, size }),
            _ => Err(Error::Format(format!(
                "window {offset:#x}+{size:#x} runs past its storage ({:#x})",
                base.size()
            ))),
        }
    }

    /// The window as a [`Shared`].
    ///
    /// # Errors
    ///
    /// As [`SubStorage::new`].
    pub fn shared(base: Shared, offset: u64, size: u64) -> Result<Shared> {
        Ok(Arc::new(SubStorage::new(base, offset, size)?))
    }
}

impl Storage for SubStorage {
    fn size(&self) -> u64 {
        self.size
    }

    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()> {
        check_range(offset, buf.len(), self.size, "window")?;
        self.base.read_at(self.offset + offset, buf)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_impossible_lengths_before_allocating() {
        assert!(read_vec(&MemStorage(Vec::new()), 1, u64::MAX).is_err());
    }

    #[test]
    fn a_positional_read_fills_the_buffer_from_its_offset() {
        let dir = std::env::temp_dir().join(format!("relift-storage-{}", std::process::id()));
        std::fs::create_dir_all(&dir).expect("a scratch directory");
        let path = dir.join("f.bin");
        relift_cache::write_if_changed(&path, &(0..=255u8).collect::<Vec<_>>()).expect("written");
        let f = File::open(&path).expect("opened");
        let mut buf = [0u8; 4];
        read_exact_at(&f, 10, &mut buf).expect("reads");
        assert_eq!(buf, [10, 11, 12, 13]);
        let mut again = [0u8; 2];
        read_exact_at(&f, 0, &mut again).expect("reads again");
        assert_eq!(again, [0, 1]);
        let err = read_exact_at(&f, 254, &mut buf).expect_err("the file ends first");
        assert_eq!(err.kind(), std::io::ErrorKind::UnexpectedEof);
        std::fs::remove_dir_all(&dir).expect("removed");
    }
}
