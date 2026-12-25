//! The one error type of the format readers.

use std::fmt;

/// A failure to read a file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input ends before a field the format requires.
    TooShort(usize),
    /// The input breaks the format; the text says where.
    Malformed(String),
    /// A valid file that relift does not handle; the text says what.
    Unsupported(String),
    /// A decompression stream is corrupt or larger than the limit.
    Compression(String),
    /// A tape expands to more segments than the limit allows.
    TooLarge,
    /// A machine name is none of the seven.
    UnknownMachine(String),
}

/// The result type of the format readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(f, "malformed: {n} bytes is too short"),
            Error::Malformed(m) => write!(f, "malformed: {m}"),
            Error::Unsupported(m) => write!(f, "unsupported: {m}"),
            Error::Compression(m) => write!(f, "malformed: compressed data: {m}"),
            Error::TooLarge => write!(f, "unsupported: the tape expands past the segment limit"),
            Error::UnknownMachine(s) => write!(
                f,
                "unknown machine `{s}` (zx48 zx128 zxp2 zxp3 cpc464 cpc664 cpc6128)"
            ),
        }
    }
}

impl std::error::Error for Error {}

impl Error {
    pub(crate) fn malformed(m: impl Into<String>) -> Error {
        Error::Malformed(m.into())
    }
}
