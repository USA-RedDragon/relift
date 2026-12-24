//! The one error type of the cartridge reader.

use std::fmt;

use crate::scheme::Scheme;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// The image is larger than the 1 MiB no known scheme reaches.
    TooLarge(usize),
    /// No scheme takes an image of this size.
    UnknownSize(usize),
    /// The overridden scheme does not take an image of this size.
    SizeMismatch {
        /// The scheme asked for.
        scheme: Scheme,
        /// The image size.
        len: usize,
    },
    /// A scheme name the reader does not know.
    UnknownScheme(String),
}

/// The result type of the cartridge reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::TooLarge(n) => write!(f, "unsupported: {n} bytes is more than 1 MiB"),
            Error::UnknownSize(n) => write!(f, "unsupported: no scheme takes {n} bytes"),
            Error::SizeMismatch { scheme, len } => write!(
                f,
                "unsupported: scheme {} does not take {len} bytes",
                scheme.name()
            ),
            Error::UnknownScheme(s) => write!(f, "unsupported: unknown scheme {s:?}"),
        }
    }
}

impl std::error::Error for Error {}
