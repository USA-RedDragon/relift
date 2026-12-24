//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge or BIOS image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// No layout takes an image of this size.
    UnknownSize(usize),
    /// A layout name the reader does not know.
    UnknownLayout(String),
    /// The overridden layout does not take an image of this size.
    SizeMismatch {
        /// The layout asked for.
        layout: String,
        /// The image size.
        len: usize,
    },
    /// A BIOS image of the wrong size.
    BadBios(usize),
}

/// The result type of the reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::UnknownSize(n) => write!(f, "unsupported: no layout takes {n} bytes"),
            Error::UnknownLayout(s) => write!(f, "unsupported: unknown layout {s:?}"),
            Error::SizeMismatch { layout, len } => {
                write!(f, "unsupported: layout {layout} does not take {len} bytes")
            }
            Error::BadBios(n) => write!(f, "malformed: a BIOS is 2048 bytes, not {n}"),
        }
    }
}

impl std::error::Error for Error {}
