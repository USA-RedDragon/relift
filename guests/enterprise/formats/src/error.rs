//! The one error type of the Enterprise readers.

use std::fmt;

/// A failure to read a file or disk image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes to read.
    Empty,
    /// The image is shorter than its own header says it must be.
    Truncated(&'static str),
    /// The image is not a layout this crate knows; the reason is attached.
    Unsupported(String),
}

/// The result type of the Enterprise readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::Truncated(what) => write!(f, "malformed: truncated {what}"),
            Error::Unsupported(why) => write!(f, "unsupported: {why}"),
        }
    }
}

impl std::error::Error for Error {}
