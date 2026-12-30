//! Errors from a disc reader or its system-area parser.

use std::fmt;
use std::io::ErrorKind;

/// A failure to read a disc image, its IPL, its file system or an executable.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// A read of the backing file failed; the kind and the message.
    Io(ErrorKind, String),
    /// The input ends before `what` is complete.
    Truncated {
        /// What was being read.
        what: &'static str,
        /// Bytes needed.
        needed: usize,
        /// Bytes present.
        have: usize,
    },
    /// The system area lacks the expected hardware identifier.
    BadHardwareId(&'static str),
    /// A header field holds a value the format does not allow.
    BadField {
        /// The field name.
        field: &'static str,
        /// What is wrong with it.
        reason: String,
    },
    /// The CUE sheet is malformed; the 1-based line and the reason.
    Cue {
        /// The line of the sheet.
        line: usize,
        /// What is wrong with it.
        reason: String,
    },
    /// The CloneCD control file is malformed; the 1-based line and the reason.
    Ccd {
        /// The line of the file.
        line: usize,
        /// What is wrong with it.
        reason: String,
    },
    /// The ISO 9660 structures are malformed.
    Iso(String),
    /// The image is valid but uses something this reader does not handle.
    Unsupported(String),
    /// The sector is outside the disc.
    OutOfRange(i64),
    /// A user-data read of a sector that is not in a data track.
    NotData(u32),
    /// A raw read of a sector the image cannot give as 2352 bytes.
    NoRaw(u32),
    /// An audio read of a track that is not an audio track.
    NotAudio(u8),
    /// A track number that is not on the disc.
    NoTrack(u8),
    /// A path that is not on the disc.
    NotFound(String),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl From<std::io::Error> for Error {
    fn from(e: std::io::Error) -> Error {
        Error::Io(e.kind(), e.to_string())
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(_, m) => write!(f, "read failed: {m}"),
            Error::Truncated { what, needed, have } => {
                write!(f, "truncated: {what} needs {needed} bytes, {have} present")
            }
            Error::BadHardwareId(reason) => f.write_str(reason),
            Error::BadField { field, reason } => write!(f, "malformed: {field}: {reason}"),
            Error::Cue { line, reason } => write!(f, "malformed CUE sheet, line {line}: {reason}"),
            Error::Ccd { line, reason } => write!(f, "malformed CCD file, line {line}: {reason}"),
            Error::Iso(m) => write!(f, "malformed ISO 9660: {m}"),
            Error::Unsupported(m) => write!(f, "unsupported: {m}"),
            Error::OutOfRange(l) => write!(f, "sector {l} is outside the disc"),
            Error::NotData(l) => write!(f, "sector {l} is not in a data track"),
            Error::NoRaw(l) => write!(f, "sector {l} has no raw 2352-byte form in this image"),
            Error::NotAudio(t) => write!(f, "track {t} is not an audio track"),
            Error::NoTrack(t) => write!(f, "the disc has no track {t}"),
            Error::NotFound(p) => write!(f, "not found: {p}"),
        }
    }
}

impl std::error::Error for Error {}
