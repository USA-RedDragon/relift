//! The one error type of the disc reader.

use std::fmt;
use std::io::ErrorKind;

/// A failure to read a disc image or its boot record.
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
    /// No data track starts with the PC-FX identifier.
    NotPcfx,
    /// A field holds a value the format does not allow.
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
    /// A file the sheet names cannot be opened.
    Iso(String),
    /// The image is valid but uses something this reader does not handle.
    Unsupported(String),
    /// The sector is outside the disc.
    OutOfRange(i64),
    /// A user-data read of a sector that is not in a data track.
    NotData(u32),
    /// A raw read of a sector the image cannot give as 2352 bytes.
    NoRaw(u32),
}

/// The result type of the disc reader.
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
            Error::NotPcfx => write!(
                f,
                "not a PC-FX disc: no data track starts with `PC-FX:Hu_CD-ROM`"
            ),
            Error::BadField { field, reason } => write!(f, "malformed: {field}: {reason}"),
            Error::Cue { line, reason } => write!(f, "malformed CUE sheet, line {line}: {reason}"),
            Error::Iso(m) => write!(f, "unreadable track file: {m}"),
            Error::Unsupported(m) => write!(f, "unsupported: {m}"),
            Error::OutOfRange(l) => write!(f, "sector {l} is outside the disc"),
            Error::NotData(l) => write!(f, "sector {l} is not in a data track"),
            Error::NoRaw(l) => write!(f, "sector {l} has no raw 2352-byte form in this image"),
        }
    }
}

impl std::error::Error for Error {}
