//! The one error type of the file readers.

use std::fmt;

/// A failure to read a file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The file has no bytes to read.
    Empty,
    /// The file ends inside a structure; the structure is named.
    Truncated(&'static str),
    /// The bytes break a rule of the format; the reason is attached.
    Malformed(String),
    /// The file is not a layout this crate knows; the reason is attached.
    Unsupported(String),
}

/// The result type of the file readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the file has no bytes"),
            Error::Truncated(what) => write!(f, "malformed: truncated {what}"),
            Error::Malformed(why) => write!(f, "malformed: {why}"),
            Error::Unsupported(why) => write!(f, "unsupported: {why}"),
        }
    }
}

impl std::error::Error for Error {}
