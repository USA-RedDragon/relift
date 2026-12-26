//! The one error type of the X68000 media readers.

use std::fmt;

/// A failure to read an image, a file system or an executable.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input has no bytes.
    Empty,
    /// The input ends before the structure named here is complete.
    Truncated(&'static str),
    /// The input is not a layout this crate reads.
    Malformed(String),
    /// The input is a layout this crate names but does not read.
    Unsupported(String),
    /// A raw image of this size fits no geometry.
    UnknownSize(usize),
    /// A path component does not exist.
    NotFound(String),
    /// A path component that must be a directory is a file.
    NotADirectory(String),
    /// A file was asked for and the path names a directory.
    IsADirectory(String),
    /// A sector the structure needs is not in the image.
    Unreadable(String),
    /// A cluster chain is broken, loops or ends early.
    BadChain(String),
    /// A relocation stream of an executable is invalid.
    BadRelocation(String),
}

/// The result type of the X68000 media readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::Truncated(what) => write!(f, "malformed: truncated {what}"),
            Error::Malformed(why) => write!(f, "malformed: {why}"),
            Error::Unsupported(what) => write!(f, "unsupported: {what}"),
            Error::UnknownSize(n) => write!(f, "unsupported: no image layout takes {n} bytes"),
            Error::NotFound(p) => write!(f, "not found: {p}"),
            Error::NotADirectory(p) => write!(f, "not a directory: {p}"),
            Error::IsADirectory(p) => write!(f, "is a directory: {p}"),
            Error::Unreadable(what) => write!(f, "malformed: {what} is not in the image"),
            Error::BadChain(why) => write!(f, "malformed: {why}"),
            Error::BadRelocation(why) => write!(f, "malformed: relocation: {why}"),
        }
    }
}

impl std::error::Error for Error {}
