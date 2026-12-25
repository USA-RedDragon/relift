//! The one error type of the cartridge reader.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image ends before the header does (`$21D0`).
    TooShort(usize),
    /// The image is larger than the 2 MiB the 21-bit cartridge bus reaches.
    TooLarge(usize),
    /// The maker string at `$21A4` is not `NINTENDO`.
    NoMaker,
}

/// The result type of the cartridge reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(
                f,
                "malformed: {n} bytes ends before the header at $2100-$21CF"
            ),
            Error::TooLarge(n) => write!(
                f,
                "unsupported: {n} bytes is larger than the 2 MiB cartridge bus"
            ),
            Error::NoMaker => write!(f, "malformed: no NINTENDO string at $21A4"),
        }
    }
}

impl std::error::Error for Error {}
