//! The JAR container: a zip archive with `META-INF/MANIFEST.MF`. Entries
//! are listed and read by name; encrypted entries and names that leave the
//! archive are refused. Class files are found both by their `.class` path
//! and by the `0xCAFEBABE` magic, so a class stored under another name (a
//! resource a game loads with `Class.forName` after copying, or a class
//! hidden in a data file) is lifted too.

use std::collections::HashMap;
use std::fmt;
use std::io::{Cursor, Read};
use std::path::Path;

use crate::manifest::{AttrError, Manifest};

/// The most bytes [`Jar::read`] returns for one entry.
pub const MAX_ENTRY_BYTES: u64 = 1 << 30;

/// The manifest's path in the archive.
pub const MANIFEST_PATH: &str = "META-INF/MANIFEST.MF";

/// The first four bytes of every class file.
pub const CLASS_MAGIC: [u8; 4] = [0xca, 0xfe, 0xba, 0xbe];

/// Why a JAR was refused or an entry could not be read.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum JarError {
    /// The file could not be read.
    Io(String),
    /// The bytes are not a well-formed zip archive.
    Zip(String),
    /// An entry has the encryption flag set.
    EncryptedEntry {
        /// The entry's name.
        name: String,
    },
    /// An entry's name is absolute or reaches outside the archive.
    UnsafeName {
        /// The entry's name.
        name: String,
    },
    /// Two entries share one name.
    DuplicateName {
        /// The shared name.
        name: String,
    },
    /// No entry has the name.
    MissingEntry {
        /// The name asked for.
        name: String,
    },
    /// An entry is larger than [`MAX_ENTRY_BYTES`].
    EntryTooLarge {
        /// The entry's name.
        name: String,
        /// Its uncompressed size in bytes.
        size: u64,
    },
    /// The manifest does not parse.
    Manifest(AttrError),
}

impl fmt::Display for JarError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(e) => write!(f, "cannot read the JAR: {e}"),
            Self::Zip(e) => write!(f, "not a well-formed zip archive: {e}"),
            Self::EncryptedEntry { name } => {
                write!(f, "entry {name:?} is encrypted; encrypted JARs are refused")
            }
            Self::UnsafeName { name } => {
                write!(f, "entry name {name:?} is absolute or leaves the archive")
            }
            Self::DuplicateName { name } => write!(f, "two entries are named {name:?}"),
            Self::MissingEntry { name } => write!(f, "no entry named {name:?}"),
            Self::EntryTooLarge { name, size } => write!(
                f,
                "entry {name:?} is {size} bytes, over the {MAX_ENTRY_BYTES} limit"
            ),
            Self::Manifest(e) => write!(f, "{MANIFEST_PATH}: {e}"),
        }
    }
}

impl std::error::Error for JarError {}

/// One file of the archive.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The entry's name inside the archive.
    pub name: String,
    /// The size of the data once uncompressed.
    pub size: u64,
    /// The CRC-32 of the uncompressed data.
    pub crc32: u32,
    /// Whether the entry is a directory.
    pub is_dir: bool,
}

/// An opened JAR.
pub struct Jar {
    zip: zip::ZipArchive<Cursor<Vec<u8>>>,
    entries: Vec<Entry>,
    index: HashMap<String, usize>,
    len: u64,
}

fn unsafe_name(name: &str) -> bool {
    if name.starts_with('/') || name.starts_with('\\') || name.contains('\0') {
        return true;
    }
    let bytes = name.as_bytes();
    if bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic() {
        return true;
    }
    name.split(['/', '\\']).any(|part| part == "..")
}

fn zip_error(e: &zip::result::ZipError) -> JarError {
    JarError::Zip(e.to_string())
}

impl Jar {
    /// Reads the file at `path`.
    ///
    /// # Errors
    ///
    /// The file cannot be read, or [`Jar::from_bytes`] refuses it.
    pub fn open(path: impl AsRef<Path>) -> Result<Self, JarError> {
        let bytes = std::fs::read(path).map_err(|e| JarError::Io(e.to_string()))?;
        Self::from_bytes(bytes)
    }

    /// Opens a JAR held in memory.
    ///
    /// # Errors
    ///
    /// The bytes are not a zip archive, or an entry is encrypted, unsafely
    /// named or repeated.
    pub fn from_bytes(bytes: Vec<u8>) -> Result<Self, JarError> {
        let len = bytes.len() as u64;
        let mut zip = zip::ZipArchive::new(Cursor::new(bytes)).map_err(|e| zip_error(&e))?;
        let mut entries = Vec::with_capacity(zip.len());
        let mut index = HashMap::with_capacity(zip.len());
        for i in 0..zip.len() {
            let file = zip.by_index_raw(i).map_err(|e| zip_error(&e))?;
            let name = file.name().map_err(|e| zip_error(&e))?.into_owned();
            if file.encrypted() {
                return Err(JarError::EncryptedEntry { name });
            }
            if unsafe_name(&name) {
                return Err(JarError::UnsafeName { name });
            }
            let entry = Entry {
                name: name.clone(),
                size: file.size(),
                crc32: file.crc32(),
                is_dir: file.is_dir(),
            };
            if index.insert(name.clone(), entries.len()).is_some() {
                return Err(JarError::DuplicateName { name });
            }
            entries.push(entry);
        }
        Ok(Self {
            zip,
            entries,
            index,
            len,
        })
    }

    /// The archive's size in bytes.
    #[must_use]
    pub fn len(&self) -> u64 {
        self.len
    }

    /// Whether the archive has no entries.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    /// Every entry, in archive order, directories included.
    #[must_use]
    pub fn entries(&self) -> &[Entry] {
        &self.entries
    }

    /// The entry with this name.
    #[must_use]
    pub fn entry(&self, name: &str) -> Option<&Entry> {
        self.index.get(name).map(|&i| &self.entries[i])
    }

    /// The uncompressed bytes of the entry named `name`.
    ///
    /// # Errors
    ///
    /// No entry has the name, it is over [`MAX_ENTRY_BYTES`], or its data is
    /// damaged.
    pub fn read(&mut self, name: &str) -> Result<Vec<u8>, JarError> {
        let &i = self.index.get(name).ok_or_else(|| JarError::MissingEntry {
            name: name.to_owned(),
        })?;
        let size = self.entries[i].size;
        if size > MAX_ENTRY_BYTES {
            return Err(JarError::EntryTooLarge {
                name: name.to_owned(),
                size,
            });
        }
        let mut file = self.zip.by_index(i).map_err(|e| zip_error(&e))?;
        let mut out = Vec::with_capacity(usize::try_from(size).unwrap_or(0));
        (&mut file)
            .take(MAX_ENTRY_BYTES + 1)
            .read_to_end(&mut out)
            .map_err(|e| JarError::Zip(format!("{name}: {e}")))?;
        if out.len() as u64 != size {
            return Err(JarError::Zip(format!(
                "{name}: read {} bytes, the header says {size}",
                out.len()
            )));
        }
        Ok(out)
    }

    /// The manifest, or `None` when the archive has none.
    ///
    /// # Errors
    ///
    /// The manifest cannot be read or does not parse.
    pub fn manifest(&mut self) -> Result<Option<Manifest>, JarError> {
        let name = self
            .entries
            .iter()
            .find(|e| e.name.eq_ignore_ascii_case(MANIFEST_PATH))
            .map(|e| e.name.clone());
        let Some(name) = name else {
            return Ok(None);
        };
        let bytes = self.read(&name)?;
        Manifest::parse(&bytes)
            .map(Some)
            .map_err(JarError::Manifest)
    }

    /// The names of the entries that hold a class file: every non-directory
    /// entry whose data starts with [`CLASS_MAGIC`], in archive order.
    ///
    /// # Errors
    ///
    /// An entry's data cannot be read.
    pub fn class_entries(&mut self) -> Result<Vec<String>, JarError> {
        let mut out = Vec::new();
        for i in 0..self.entries.len() {
            if self.entries[i].is_dir || self.entries[i].size < 4 {
                continue;
            }
            let mut file = self.zip.by_index(i).map_err(|e| zip_error(&e))?;
            let mut head = [0u8; 4];
            let mut got = 0;
            while got < 4 {
                let n = file
                    .read(&mut head[got..])
                    .map_err(|e| JarError::Zip(format!("{}: {e}", self.entries[i].name)))?;
                if n == 0 {
                    break;
                }
                got += n;
            }
            if got == 4 && head == CLASS_MAGIC {
                out.push(self.entries[i].name.clone());
            }
        }
        Ok(out)
    }
}
