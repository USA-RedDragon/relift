//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// The ROM is shorter than the 512 bytes of vectors and header; the
    /// length is attached.
    TooShort(usize),
}

/// The result type of the cartridge reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::TooShort(n) => write!(
                f,
                "malformed: {n} bytes is shorter than the 512 bytes of vectors and header"
            ),
        }
    }
}

impl std::error::Error for Error {}
