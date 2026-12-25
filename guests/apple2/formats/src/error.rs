//! The one error type of the Apple II image readers.

use std::fmt;

/// A failure to read an Apple II disk or ROM image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// No container takes an image of this size.
    UnknownFormat(usize),
    /// A structure is damaged or inconsistent.
    Malformed(String),
    /// A field points outside the file.
    Bounds {
        /// What the field describes.
        what: String,
        /// The offset it names.
        offset: u64,
        /// The length it names.
        len: u64,
        /// The file length.
        file_len: u64,
    },
    /// A valid feature the reader does not take.
    Unsupported(String),
    /// A sector order name the reader does not know.
    UnknownOrder(String),
    /// Neither DOS 3.3 nor ProDOS structures were found.
    NoFileSystem,
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::UnknownFormat(n) => write!(f, "unsupported: no container takes {n} bytes"),
            Error::Malformed(s) => write!(f, "malformed: {s}"),
            Error::Bounds {
                what,
                offset,
                len,
                file_len,
            } => write!(
                f,
                "malformed: {what} at {offset} for {len} bytes is outside the {file_len}-byte file"
            ),
            Error::Unsupported(s) => write!(f, "unsupported: {s}"),
            Error::UnknownOrder(s) => write!(f, "unsupported: unknown sector order {s:?}"),
            Error::NoFileSystem => write!(f, "no DOS 3.3 or ProDOS volume found"),
        }
    }
}

impl std::error::Error for Error {}
