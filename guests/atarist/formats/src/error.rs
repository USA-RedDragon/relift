//! The one error type of the Atari ST readers.

use std::fmt;

/// A failure to read an Atari ST image or file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input has no bytes.
    Empty,
    /// The input ends before a structure it declares.
    Truncated {
        /// What was being read.
        what: &'static str,
        /// The byte offset the structure needs.
        need: usize,
        /// The input length.
        len: usize,
    },
    /// A magic number or signature does not match.
    BadMagic {
        /// What was being read.
        what: &'static str,
        /// The value found.
        found: u32,
    },
    /// A field holds a value the format does not allow.
    Invalid {
        /// What was being read.
        what: &'static str,
        /// Why the value is refused.
        why: String,
    },
    /// A sector the disk does not hold.
    NoSector {
        /// Track.
        track: u8,
        /// Side.
        side: u8,
        /// Sector number, from 1.
        sector: u8,
    },
    /// A path that names no file or directory of the disk.
    NotFound(String),
    /// The input is none of the inputs this crate reads.
    Unrecognised,
}

/// The result type of the Atari ST readers.
pub type Result<T> = std::result::Result<T, Error>;

impl Error {
    pub(crate) fn invalid(what: &'static str, why: impl Into<String>) -> Self {
        Error::Invalid {
            what,
            why: why.into(),
        }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the input has no bytes"),
            Error::Truncated { what, need, len } => write!(
                f,
                "malformed: {what} needs {need} bytes, the input has {len}"
            ),
            Error::BadMagic { what, found } => {
                write!(f, "malformed: {what} has magic {found:#x}")
            }
            Error::Invalid { what, why } => write!(f, "malformed: {what}: {why}"),
            Error::NoSector {
                track,
                side,
                sector,
            } => write!(
                f,
                "missing: track {track} side {side} sector {sector} is not on the disk"
            ),
            Error::NotFound(p) => write!(f, "missing: {p} is not on the disk"),
            Error::Unrecognised => write!(f, "unsupported: not an Atari ST image or file"),
        }
    }
}

impl std::error::Error for Error {}

pub(crate) fn need(what: &'static str, b: &[u8], end: usize) -> Result<()> {
    if b.len() < end {
        Err(Error::Truncated {
            what,
            need: end,
            len: b.len(),
        })
    } else {
        Ok(())
    }
}

pub(crate) fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

pub(crate) fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

pub(crate) fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

pub(crate) fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}
