//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image is shorter than one 64 KiB bank.
    TooShort(usize),
    /// The image is longer than the 16 MiB the bank registers reach.
    TooLong(usize),
    /// The image is not a whole number of 64 KiB banks.
    NotBanks(usize),
    /// The footer does not start with a far jump (`0xEA`).
    NoJump(u8),
}

/// The result type of the cartridge reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(f, "malformed: {n} bytes is shorter than one 64 KiB bank"),
            Error::TooLong(n) => write!(f, "unsupported: {n} bytes is more than 16 MiB"),
            Error::NotBanks(n) => write!(
                f,
                "malformed: {n} bytes is not a whole number of 64 KiB banks"
            ),
            Error::NoJump(b) => write!(
                f,
                "malformed: the footer starts with {b:#04x}, not the far jump 0xea"
            ),
        }
    }
}

impl std::error::Error for Error {}
