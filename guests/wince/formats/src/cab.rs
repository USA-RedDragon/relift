//! CAB (MSCF) installers: the folder and file listing with the compression of
//! each folder, and extraction by member name with a bound on the bytes
//! produced. The container and the MSZIP and LZX decoders are the `cab` crate.

use std::fmt;
use std::io::{Cursor, Read};
use std::panic::{AssertUnwindSafe, catch_unwind};

pub const DEFAULT_MAX_MEMBER: u64 = 256 << 20;
pub const DEFAULT_MAX_TOTAL: u64 = 1 << 30;

/// Why a cabinet or one of its members was refused.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    NotCab,
    Malformed(String),
    UnsupportedCompression(Compression),
    NoSuchMember(String),
    MemberTooLarge {
        name: String,
        size: u64,
        limit: u64,
    },
    TotalTooLarge {
        limit: u64,
    },
    ShortMember {
        name: String,
        expected: u64,
        got: u64,
    },
    Decode(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NotCab => write!(f, "not a cabinet: the MSCF signature is missing"),
            Self::Malformed(m) => write!(f, "malformed cabinet: {m}"),
            Self::UnsupportedCompression(c) => {
                write!(f, "the {c} compression of this folder is not supported")
            }
            Self::NoSuchMember(n) => write!(f, "no member named {n}"),
            Self::MemberTooLarge { name, size, limit } => {
                write!(
                    f,
                    "member {name} declares {size} bytes, over the limit of {limit}"
                )
            }
            Self::TotalTooLarge { limit } => {
                write!(
                    f,
                    "the members add up to more than the limit of {limit} bytes"
                )
            }
            Self::ShortMember {
                name,
                expected,
                got,
            } => {
                write!(f, "member {name} ends after {got} of {expected} bytes")
            }
            Self::Decode(m) => write!(f, "cannot decompress: {m}"),
        }
    }
}

impl std::error::Error for Error {}

/// The compression of one folder.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Compression {
    Stored,
    MsZip,
    Lzx { window_bits: u8 },
    Quantum { level: u16, memory: u16 },
}

impl fmt::Display for Compression {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Stored => write!(f, "stored"),
            Self::MsZip => write!(f, "MSZIP"),
            Self::Lzx { window_bits } => write!(f, "LZX window 2^{window_bits}"),
            Self::Quantum { .. } => write!(f, "Quantum"),
        }
    }
}

fn kind_of(c: ::cab::CompressionType) -> Compression {
    match c {
        ::cab::CompressionType::None => Compression::Stored,
        ::cab::CompressionType::MsZip => Compression::MsZip,
        ::cab::CompressionType::Quantum(level, memory) => Compression::Quantum { level, memory },
        ::cab::CompressionType::Lzx(w) => Compression::Lzx {
            window_bits: window_bits(&format!("{w:?}")),
        },
    }
}

fn window_bits(name: &str) -> u8 {
    match name {
        "KB32" => 15,
        "KB64" => 16,
        "KB128" => 17,
        "KB256" => 18,
        "KB512" => 19,
        "MB1" => 20,
        "MB2" => 21,
        "MB4" => 22,
        "MB8" => 23,
        "MB16" => 24,
        _ => 25,
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Folder {
    pub compression: Compression,
    pub data_blocks: u16,
    pub members: usize,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Member {
    pub name: String,
    pub size: u32,
    pub folder: usize,
    pub read_only: bool,
    pub hidden: bool,
    pub system: bool,
}

/// An open cabinet over borrowed bytes.
pub struct Archive<'a> {
    inner: ::cab::Cabinet<Cursor<&'a [u8]>>,
    folders: Vec<Folder>,
    members: Vec<Member>,
    max_member: u64,
    max_total: u64,
    produced: u64,
}

fn guarded<T>(f: impl FnOnce() -> T) -> Result<T, Error> {
    catch_unwind(AssertUnwindSafe(f)).map_err(|_| Error::Decode("the decoder panicked".into()))
}

impl<'a> Archive<'a> {
    /// Opens a cabinet and lists its folders and members.
    ///
    /// # Errors
    /// [`Error::NotCab`] without the MSCF signature, [`Error::Malformed`]
    /// for a broken header, folder or file table.
    pub fn open(bytes: &'a [u8]) -> Result<Self, Error> {
        Self::open_with(bytes, DEFAULT_MAX_MEMBER, DEFAULT_MAX_TOTAL)
    }

    /// Like [`Archive::open`], with the bound on one member and on all the
    /// bytes this archive will ever hand out.
    ///
    /// # Errors
    /// As [`Archive::open`], and [`Error::TotalTooLarge`] when the declared
    /// member sizes add up to more than `max_total`.
    pub fn open_with(bytes: &'a [u8], max_member: u64, max_total: u64) -> Result<Self, Error> {
        if bytes.get(..4) != Some(b"MSCF") {
            return Err(Error::NotCab);
        }
        let inner = guarded(|| ::cab::Cabinet::new(Cursor::new(bytes)))?
            .map_err(|e| Error::Malformed(e.to_string()))?;
        let mut folders = Vec::new();
        let mut members = Vec::new();
        let mut declared = 0u64;
        for (i, folder) in inner.folder_entries().enumerate() {
            let mut n = 0;
            for file in folder.file_entries() {
                n += 1;
                declared += u64::from(file.uncompressed_size());
                members.push(Member {
                    name: file.name().to_string(),
                    size: file.uncompressed_size(),
                    folder: i,
                    read_only: file.is_read_only(),
                    hidden: file.is_hidden(),
                    system: file.is_system(),
                });
            }
            folders.push(Folder {
                compression: kind_of(folder.compression_type()),
                data_blocks: folder.num_data_blocks(),
                members: n,
            });
        }
        if declared > max_total {
            return Err(Error::TotalTooLarge { limit: max_total });
        }
        Ok(Self {
            inner,
            folders,
            members,
            max_member,
            max_total,
            produced: 0,
        })
    }

    #[must_use]
    pub fn folders(&self) -> &[Folder] {
        &self.folders
    }

    #[must_use]
    pub fn members(&self) -> &[Member] {
        &self.members
    }

    /// The bytes of one member.
    ///
    /// # Errors
    /// [`Error::UnsupportedCompression`] for a Quantum folder,
    /// [`Error::MemberTooLarge`] and [`Error::TotalTooLarge`] over the
    /// bounds, [`Error::ShortMember`] when the data ends early,
    /// [`Error::Decode`] for corrupt compressed data.
    pub fn extract(&mut self, name: &str) -> Result<Vec<u8>, Error> {
        let member = self
            .members
            .iter()
            .find(|m| m.name == name)
            .cloned()
            .ok_or_else(|| Error::NoSuchMember(name.to_string()))?;
        let compression = self.folders[member.folder].compression;
        if matches!(compression, Compression::Quantum { .. }) {
            return Err(Error::UnsupportedCompression(compression));
        }
        let size = u64::from(member.size);
        if size > self.max_member {
            return Err(Error::MemberTooLarge {
                name: member.name,
                size,
                limit: self.max_member,
            });
        }
        if self.produced.saturating_add(size) > self.max_total {
            return Err(Error::TotalTooLarge {
                limit: self.max_total,
            });
        }
        let inner = &mut self.inner;
        let out = guarded(|| -> Result<Vec<u8>, Error> {
            let reader = inner
                .read_file(name)
                .map_err(|e| Error::Decode(e.to_string()))?;
            let mut out = Vec::new();
            reader
                .take(size)
                .read_to_end(&mut out)
                .map_err(|e| Error::Decode(e.to_string()))?;
            Ok(out)
        })??;
        if out.len() as u64 != size {
            return Err(Error::ShortMember {
                name: member.name,
                expected: size,
                got: out.len() as u64,
            });
        }
        self.produced += size;
        Ok(out)
    }
}
