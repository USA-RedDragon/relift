//! Random-access byte sources behind a disc: memory and files.

use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;
use std::sync::Mutex;

use crate::error::{Error, Result};

/// A readable byte range addressed by offset.
pub trait Storage: Send + Sync {
    /// The length in bytes.
    fn len(&self) -> u64;

    /// Whether the source is empty.
    fn is_empty(&self) -> bool {
        self.len() == 0
    }

    /// Fill `buf` from `offset`.
    ///
    /// # Errors
    ///
    /// The range is outside the source or the read fails.
    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()>;
}

/// A source in memory.
#[derive(Clone, Debug)]
pub struct Memory(pub Vec<u8>);

impl Storage for Memory {
    fn len(&self) -> u64 {
        self.0.len() as u64
    }

    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()> {
        let start = usize::try_from(offset).map_err(|_| short(buf.len(), 0))?;
        let end = start.checked_add(buf.len()).ok_or(short(buf.len(), 0))?;
        match self.0.get(start..end) {
            Some(src) => {
                buf.copy_from_slice(src);
                Ok(())
            }
            None => Err(short(buf.len(), self.0.len().saturating_sub(start))),
        }
    }
}

/// A source in a file, read through one lock.
#[derive(Debug)]
pub struct FileStorage {
    file: Mutex<File>,
    len: u64,
}

impl FileStorage {
    /// Open `path` as a source.
    ///
    /// # Errors
    ///
    /// The path is not a readable regular file.
    pub fn open(path: &Path) -> Result<FileStorage> {
        let meta = path.metadata()?;
        if !meta.is_file() {
            return Err(Error::Unsupported(format!(
                "{} is not a regular file",
                path.display()
            )));
        }
        Ok(FileStorage {
            file: Mutex::new(File::open(path)?),
            len: meta.len(),
        })
    }
}

impl Storage for FileStorage {
    fn len(&self) -> u64 {
        self.len
    }

    fn read_at(&self, offset: u64, buf: &mut [u8]) -> Result<()> {
        let end = offset.checked_add(buf.len() as u64);
        if end.is_none_or(|e| e > self.len) {
            return Err(short(buf.len(), self.len.saturating_sub(offset) as usize));
        }
        let mut file = self
            .file
            .lock()
            .map_err(|_| Error::Unsupported("the file lock is poisoned".to_owned()))?;
        file.seek(SeekFrom::Start(offset))?;
        file.read_exact(buf)?;
        Ok(())
    }
}

fn short(needed: usize, have: usize) -> Error {
    Error::Truncated {
        what: "image data",
        needed,
        have,
    }
}
