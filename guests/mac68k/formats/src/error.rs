//! The one error type of the classic Macintosh readers.

use std::fmt;

/// A failure to read a classic Macintosh container, volume or structure.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input has no bytes to read.
    Empty,
    /// The input is shorter than its own header says it must be.
    Truncated(&'static str),
    /// A structure is present but inconsistent; the reason is attached.
    Malformed(String),
    /// The input is a layout this crate does not read; the reason is attached.
    Unsupported(String),
    /// The filesystem library refused the volume or a file; its message is attached.
    Volume(String),
    /// A path, resource or segment that was asked for does not exist.
    NotFound(String),
}

/// The result type of the classic Macintosh readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the input has no bytes"),
            Error::Truncated(what) => write!(f, "malformed: truncated {what}"),
            Error::Malformed(why) => write!(f, "malformed: {why}"),
            Error::Unsupported(why) => write!(f, "unsupported: {why}"),
            Error::Volume(why) => write!(f, "volume: {why}"),
            Error::NotFound(what) => write!(f, "not found: {what}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<disk_core::filesystem::FilesystemError> for Error {
    fn from(e: disk_core::filesystem::FilesystemError) -> Self {
        Error::Volume(e.to_string())
    }
}
