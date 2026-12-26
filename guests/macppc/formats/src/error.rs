//! The one error type of the readers.

use std::fmt;

/// A failure to read a file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input has no bytes to read.
    Empty,
    /// The input is shorter than its own structure says it must be.
    Truncated(&'static str),
    /// The input has a structure this crate knows, with a value that breaks it.
    Malformed(String),
    /// The input is not a layout this crate knows; the reason is attached.
    Unsupported(String),
    /// A name looked up in the input is not there.
    NotFound(String),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the input has no bytes"),
            Error::Truncated(what) => write!(f, "malformed: truncated {what}"),
            Error::Malformed(why) => write!(f, "malformed: {why}"),
            Error::Unsupported(why) => write!(f, "unsupported: {why}"),
            Error::NotFound(what) => write!(f, "not found: {what}"),
        }
    }
}

impl std::error::Error for Error {}
