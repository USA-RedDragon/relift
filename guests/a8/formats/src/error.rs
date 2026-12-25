//! The one error type of the media readers.

use std::fmt;

/// A failure to read an Atari 8-bit image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has too few bytes for what it says it holds.
    Short {
        /// The format being read.
        format: &'static str,
        /// The bytes needed.
        need: usize,
        /// The bytes present.
        have: usize,
    },
    /// The signature is not the format's.
    Signature(&'static str),
    /// No known layout takes an image of this size.
    UnknownSize {
        /// The format being read.
        format: &'static str,
        /// The image size.
        len: usize,
    },
    /// A field breaks the format.
    Malformed {
        /// The format being read.
        format: &'static str,
        /// What is wrong.
        what: String,
    },
    /// A sector number outside the disk.
    BadSector {
        /// The sector asked for.
        sector: u32,
        /// The sectors on the disk.
        count: u32,
    },
    /// A file's sector chain is broken.
    BadChain {
        /// The sector where it breaks.
        sector: u32,
        /// Why.
        what: String,
    },
    /// A stored checksum that the data does not match.
    Checksum {
        /// The format being read.
        format: &'static str,
        /// The stored value.
        stored: u32,
        /// The value of the data.
        computed: u32,
    },
    /// A cartridge type number the table does not hold.
    UnknownCartType(u32),
    /// No file by that name, or no file system.
    NotFound(String),
    /// The format can not be told from the bytes.
    Unknown,
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl Error {
    pub(crate) fn malformed(format: &'static str, what: impl Into<String>) -> Error {
        Error::Malformed {
            format,
            what: what.into(),
        }
    }

    pub(crate) fn need(format: &'static str, need: usize, have: usize) -> Result<()> {
        if have < need {
            return Err(Error::Short { format, need, have });
        }
        Ok(())
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Short { format, need, have } => {
                write!(
                    f,
                    "malformed: {format} needs {need} bytes, the image has {have}"
                )
            }
            Error::Signature(format) => write!(f, "malformed: no {format} signature"),
            Error::UnknownSize { format, len } => {
                write!(f, "unsupported: no {format} layout takes {len} bytes")
            }
            Error::Malformed { format, what } => write!(f, "malformed: {format}: {what}"),
            Error::BadSector { sector, count } => {
                write!(
                    f,
                    "malformed: sector {sector} is not on a disk of {count} sectors"
                )
            }
            Error::BadChain { sector, what } => {
                write!(
                    f,
                    "malformed: the file chain breaks at sector {sector}: {what}"
                )
            }
            Error::Checksum {
                format,
                stored,
                computed,
            } => write!(
                f,
                "malformed: {format} checksum is {stored:#010x}, the data sums to {computed:#010x}"
            ),
            Error::UnknownCartType(t) => write!(f, "unsupported: cartridge type {t}"),
            Error::NotFound(name) => write!(f, "not found: {name}"),
            Error::Unknown => write!(f, "unsupported: not an Atari 8-bit image this reader knows"),
        }
    }
}

impl std::error::Error for Error {}

pub(crate) fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

pub(crate) fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

pub(crate) fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}
