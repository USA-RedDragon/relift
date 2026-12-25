//! The one error type of the disk reader.

use std::fmt;

/// A failure to read an image or a file on it.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes to read.
    Empty,
    /// The image is shorter than its own header says it must be.
    Truncated(&'static str),
    /// The image is not a layout this crate knows; the reason is attached.
    Unsupported(String),
    /// A sector address outside the image's geometry.
    NoSector {
        /// The track byte (bit 7 is the side).
        track: u8,
        /// The sector, from 1.
        sector: u8,
    },
}

/// The result type of the disk reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::Truncated(what) => write!(f, "malformed: truncated {what}"),
            Error::Unsupported(why) => write!(f, "unsupported: {why}"),
            Error::NoSector { track, sector } => write!(
                f,
                "malformed: no sector {sector} on track {} side {}",
                track & 0x7f,
                track >> 7
            ),
        }
    }
}

impl std::error::Error for Error {}
