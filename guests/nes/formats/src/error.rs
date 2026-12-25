//! The one error type of the image readers.

use std::fmt;

/// A failure to read an image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// The image is shorter than the fixed part of its format.
    TooShort {
        /// The format.
        what: &'static str,
        /// The bytes present.
        len: usize,
    },
    /// The magic of a format is missing.
    BadMagic(&'static str),
    /// The header or a chunk declares more bytes than the file holds.
    Truncated {
        /// The bytes declared.
        declared: u64,
        /// The bytes present.
        present: u64,
    },
    /// A part of the file is malformed.
    Malformed {
        /// Offset in the file.
        offset: usize,
        /// What is wrong.
        reason: String,
    },
    /// A required UNIF chunk is missing.
    MissingChunk(&'static str),
    /// The size fits no disk layout.
    BadDiskSize(usize),
    /// The content is none of the formats.
    UnknownFormat,
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::TooShort { what, len } => {
                write!(f, "malformed: {len} bytes are too short for {what}")
            }
            Error::BadMagic(what) => write!(f, "malformed: not {what}: the magic is missing"),
            Error::Truncated { declared, present } => write!(
                f,
                "malformed: the header declares {declared} bytes, the file has {present}"
            ),
            Error::Malformed { offset, reason } => {
                write!(f, "malformed: at offset {offset}: {reason}")
            }
            Error::MissingChunk(id) => write!(f, "malformed: the {id} chunk is missing"),
            Error::BadDiskSize(n) => write!(
                f,
                "unsupported: {n} bytes is not a whole number of 65500-byte FDS or 65536-byte QD sides"
            ),
            Error::UnknownFormat => write!(f, "unsupported: not iNES, NES 2.0, UNIF, FDS or QD"),
        }
    }
}

impl std::error::Error for Error {}
