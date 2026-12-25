//! The one error type of the media readers.

use std::fmt;

/// A failure to read a C64 image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes, or too few for its header.
    Short {
        /// The format being read.
        format: &'static str,
        /// The bytes needed.
        need: usize,
        /// The bytes present.
        have: usize,
    },
    /// The signature is not the format's.
    Signature(&'static str),
    /// No known layout takes an image of this size.
    UnknownSize {
        /// The format being read.
        format: &'static str,
        /// The image size.
        len: usize,
    },
    /// A field points outside the image or breaks the format.
    Malformed {
        /// The format being read.
        format: &'static str,
        /// What is wrong.
        what: String,
    },
    /// A track or sector outside the disk.
    BadSector {
        /// The track.
        track: u8,
        /// The sector.
        sector: u8,
    },
    /// A sector chain that visits a sector twice.
    ChainLoop {
        /// The track where the loop closes.
        track: u8,
        /// The sector where the loop closes.
        sector: u8,
    },
    /// No file by that name, or no file at all.
    NotFound(String),
    /// The format can not be told from the bytes.
    Unknown,
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl Error {
    pub(crate) fn malformed(format: &'static str, what: impl Into<String>) -> Error {
        Error::Malformed {
            format,
            what: what.into(),
        }
    }

    pub(crate) fn need(format: &'static str, need: usize, have: usize) -> Result<()> {
        if have < need {
            return Err(Error::Short { format, need, have });
        }
        Ok(())
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Short { format, need, have } => {
                write!(
                    f,
                    "malformed: {format} needs {need} bytes, the image has {have}"
                )
            }
            Error::Signature(format) => write!(f, "malformed: no {format} signature"),
            Error::UnknownSize { format, len } => {
                write!(f, "unsupported: no {format} layout takes {len} bytes")
            }
            Error::Malformed { format, what } => write!(f, "malformed: {format}: {what}"),
            Error::BadSector { track, sector } => {
                write!(
                    f,
                    "malformed: track {track} sector {sector} is not on the disk"
                )
            }
            Error::ChainLoop { track, sector } => {
                write!(
                    f,
                    "malformed: the sector chain loops at track {track} sector {sector}"
                )
            }
            Error::NotFound(name) => write!(f, "not found: {name}"),
            Error::Unknown => write!(f, "unsupported: not a C64 image this reader knows"),
        }
    }
}

impl std::error::Error for Error {}
