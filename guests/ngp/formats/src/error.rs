//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image is shorter than the 48-byte header.
    TooShort(usize),
    /// The image size is not a flash size of 4, 8, 16 or 32 Mbit.
    BadSize(usize),
    /// The first 28 bytes are neither license string.
    BadLicense,
}

/// The result type of the cartridge reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(f, "malformed: {n} bytes is shorter than the header"),
            Error::BadSize(n) => write!(
                f,
                "unsupported: {n} bytes is not a 4, 8, 16 or 32 Mbit flash image"
            ),
            Error::BadLicense => write!(f, "malformed: no SNK license string at offset 0"),
        }
    }
}

impl std::error::Error for Error {}
