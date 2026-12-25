//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image is smaller than the header and vector table (1 KiB).
    TooShort(usize),
    /// The image size is not a power of two of at most 16 MiB.
    BadSize(usize),
}

/// The result type of the cartridge reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(
                f,
                "malformed: {n} bytes is shorter than the header and vector table"
            ),
            Error::BadSize(n) => write!(
                f,
                "unsupported: {n} bytes is not a power of two of at most 16 MiB"
            ),
        }
    }
}

impl std::error::Error for Error {}
