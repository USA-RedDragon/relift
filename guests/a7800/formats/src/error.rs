//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// No layout takes an image of this size.
    UnknownSize(usize),
    /// The header names a ROM longer than the file.
    Truncated {
        /// The ROM size the header declares.
        declared: usize,
        /// The bytes present after the header.
        present: usize,
    },
    /// A mapper name the reader does not know.
    UnknownMapper(String),
    /// The overridden mapper does not take an image of this size.
    SizeMismatch {
        /// The mapper asked for.
        mapper: String,
        /// The ROM size.
        len: usize,
    },
}

/// The result type of the reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::UnknownSize(n) => write!(f, "unsupported: no layout takes {n} bytes"),
            Error::Truncated { declared, present } => write!(
                f,
                "malformed: the header declares {declared} ROM bytes, the file has {present}"
            ),
            Error::UnknownMapper(s) => write!(f, "unsupported: unknown mapper {s:?}"),
            Error::SizeMismatch { mapper, len } => {
                write!(f, "unsupported: mapper {mapper} does not take {len} bytes")
            }
        }
    }
}

impl std::error::Error for Error {}
