//! The APK zip container: entry listing, reads by name, refusal of
//! encrypted entries and of names that leave the archive, the `classes*.dex`
//! sequence and the data alignment of stored entries.

use std::collections::HashMap;
use std::fmt;
use std::io::{Cursor, Read};
use std::path::Path;

/// The most bytes [`Apk::read`] returns for one entry.
pub const MAX_ENTRY_BYTES: u64 = 1 << 30;

/// Why an APK was refused or an entry could not be read.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ApkError {
    /// The file could not be read.
    Io(String),
    /// The bytes are not a well-formed zip archive.
    Zip(String),
    /// An entry has the encryption flag (general purpose bit 0) set.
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
}

impl fmt::Display for ApkError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(e) => write!(f, "cannot read the APK: {e}"),
            Self::Zip(e) => write!(f, "not a well-formed zip archive: {e}"),
            Self::EncryptedEntry { name } => {
                write!(f, "entry {name:?} is encrypted; encrypted APKs are refused")
            }
            Self::UnsafeName { name } => {
                write!(f, "entry name {name:?} is absolute or leaves the archive")
            }
            Self::DuplicateName { name } => write!(f, "two entries are named {name:?}"),
            Self::MissingEntry { name } => write!(f, "no entry named {name:?}"),
            Self::EntryTooLarge { name, size } => {
                write!(
                    f,
                    "entry {name:?} is {size} bytes, over the {MAX_ENTRY_BYTES} limit"
                )
            }
        }
    }
}

impl std::error::Error for ApkError {}

/// How an entry's data is stored.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Method {
    /// Stored as is.
    Stored,
    /// Deflate-compressed.
    Deflated,
    /// Another zip method, by name.
    Other(String),
}

/// One file of the archive.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The entry's name inside the archive.
    pub name: String,
    /// How the data is stored.
    pub method: Method,
    /// The size of the data once uncompressed.
    pub size: u64,
    /// The size of the data in the archive.
    pub compressed_size: u64,
    /// The CRC-32 of the uncompressed data.
    pub crc32: u32,
    /// Where the data starts in the archive file.
    pub data_offset: u64,
}

impl Entry {
    /// The largest power of two, up to 65536, that divides the data offset.
    #[must_use]
    pub fn data_alignment(&self) -> u64 {
        if self.data_offset == 0 {
            return 65536;
        }
        (1u64 << self.data_offset.trailing_zeros()).min(65536)
    }

    /// Whether the data is stored uncompressed.
    #[must_use]
    pub fn is_stored(&self) -> bool {
        matches!(self.method, Method::Stored)
    }
}

/// An opened APK.
pub struct Apk {
    zip: zip::ZipArchive<Cursor<Vec<u8>>>,
    entries: Vec<Entry>,
    index: HashMap<String, usize>,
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

fn zip_error(e: &zip::result::ZipError) -> ApkError {
    ApkError::Zip(e.to_string())
}

impl Apk {
    /// Reads the file at `path`.
    ///
    /// # Errors
    ///
    /// The file cannot be read, or [`Apk::from_bytes`] refuses it.
    pub fn open(path: impl AsRef<Path>) -> Result<Self, ApkError> {
        let bytes = std::fs::read(path).map_err(|e| ApkError::Io(e.to_string()))?;
        Self::from_bytes(bytes)
    }

    /// Opens an APK held in memory.
    ///
    /// # Errors
    ///
    /// The bytes are not a zip archive, an entry is encrypted, an entry name
    /// is absolute, reaches outside the archive or repeats.
    pub fn from_bytes(bytes: Vec<u8>) -> Result<Self, ApkError> {
        let mut zip = zip::ZipArchive::new(Cursor::new(bytes)).map_err(|e| zip_error(&e))?;
        let mut entries = Vec::with_capacity(zip.len());
        let mut index = HashMap::with_capacity(zip.len());
        for i in 0..zip.len() {
            let file = zip.by_index_raw(i).map_err(|e| zip_error(&e))?;
            let name = file.name().map_err(|e| zip_error(&e))?.into_owned();
            if file.encrypted() {
                return Err(ApkError::EncryptedEntry { name });
            }
            if unsafe_name(&name) {
                return Err(ApkError::UnsafeName { name });
            }
            let method = match file.compression() {
                zip::CompressionMethod::Stored => Method::Stored,
                zip::CompressionMethod::Deflated => Method::Deflated,
                other => Method::Other(format!("{other:?}")),
            };
            let entry = Entry {
                name: name.clone(),
                method,
                size: file.size(),
                compressed_size: file.compressed_size(),
                crc32: file.crc32(),
                data_offset: file.data_start().unwrap_or(0),
            };
            if index.insert(name.clone(), entries.len()).is_some() {
                return Err(ApkError::DuplicateName { name });
            }
            entries.push(entry);
        }
        Ok(Self {
            zip,
            entries,
            index,
        })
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

    /// Whether an entry has this name.
    #[must_use]
    pub fn contains(&self, name: &str) -> bool {
        self.index.contains_key(name)
    }

    /// The uncompressed bytes of the entry named `name`.
    ///
    /// # Errors
    ///
    /// No entry has the name, it is over [`MAX_ENTRY_BYTES`], or its data is
    /// damaged.
    pub fn read(&mut self, name: &str) -> Result<Vec<u8>, ApkError> {
        let &i = self.index.get(name).ok_or_else(|| ApkError::MissingEntry {
            name: name.to_owned(),
        })?;
        let size = self.entries[i].size;
        if size > MAX_ENTRY_BYTES {
            return Err(ApkError::EntryTooLarge {
                name: name.to_owned(),
                size,
            });
        }
        let mut file = self.zip.by_index(i).map_err(|e| zip_error(&e))?;
        let mut out = Vec::with_capacity(usize::try_from(size).unwrap_or(0));
        (&mut file)
            .take(MAX_ENTRY_BYTES + 1)
            .read_to_end(&mut out)
            .map_err(|e| ApkError::Zip(format!("{name}: {e}")))?;
        if out.len() as u64 != size {
            return Err(ApkError::Zip(format!(
                "{name}: read {} bytes, the header says {size}",
                out.len()
            )));
        }
        Ok(out)
    }

    /// The names of `classes.dex`, `classes2.dex`, `classes3.dex`, ... in
    /// load order, up to the first number with no entry.
    #[must_use]
    pub fn dex_names(&self) -> Vec<String> {
        let mut names = Vec::new();
        if self.contains("classes.dex") {
            names.push("classes.dex".to_owned());
            let mut n = 2u32;
            loop {
                let name = format!("classes{n}.dex");
                if !self.contains(&name) {
                    break;
                }
                names.push(name);
                n += 1;
            }
        }
        names
    }

    /// The stored entries under `lib/` that end in `.so`, with their data
    /// alignment.
    #[must_use]
    pub fn stored_libraries(&self) -> Vec<&Entry> {
        self.entries
            .iter()
            .filter(|e| e.name.starts_with("lib/") && e.name.ends_with(".so") && e.is_stored())
            .collect()
    }
}
