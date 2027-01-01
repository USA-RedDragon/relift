//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// The image exceeds the largest known cartridge layout.
    TooLarge(usize),
    /// The image is too small for a vector or has an unsupported bank layout.
    UnknownSize(usize),
}

/// The result type of the reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::TooLarge(n) => write!(
                f,
                "unsupported: {n} bytes is more than {} KiB",
                crate::cartridge::MAX_LEN / 1024
            ),
            Error::UnknownSize(1) => write!(f, "malformed: one byte cannot hold a reset vector"),
            Error::UnknownSize(n) => write!(
                f,
                "unsupported: {n} bytes is neither whole 16 KiB banks nor a smaller power of two"
            ),
        }
    }
}

impl std::error::Error for Error {}
