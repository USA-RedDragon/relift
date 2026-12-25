//! The one error type of the media readers.

use std::fmt;

/// A failure to read a microdrive, floppy, file header or ROM image.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// The image length is not one the format has.
    BadSize {
        /// What the image was read as.
        what: &'static str,
        /// Its length.
        len: usize,
    },
    /// A microdrive cartridge has no sector whose header reads.
    Unformatted,
    /// No sector holds the map (file 0xf8, block 0).
    NoMap,
    /// The map names a sector that is missing or whose block header differs.
    BadMap(String),
    /// A floppy's first sector carries no `QL5A` or `QL5B` id.
    NotQl5,
    /// A floppy header field is out of range.
    BadGeometry(String),
    /// A file's blocks or groups are missing or out of order.
    BadFile {
        /// The file number.
        file: u16,
        /// What is wrong.
        why: String,
    },
    /// A 64-byte file header or directory entry is malformed.
    BadHeader(String),
    /// The directory has no file of this name.
    NotFound(String),
    /// The bytes are not a QDOS job.
    BadJob(String),
    /// The bytes are not a QL ROM image.
    BadRom(String),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::BadSize { what, len } => {
                write!(f, "malformed: {len} bytes is not a {what}")
            }
            Error::Unformatted => write!(f, "malformed: no sector header of the cartridge reads"),
            Error::NoMap => write!(f, "malformed: no sector holds the map"),
            Error::BadMap(s) => write!(f, "malformed: map: {s}"),
            Error::NotQl5 => write!(f, "malformed: no QL5A or QL5B id in sector 0"),
            Error::BadGeometry(s) => write!(f, "malformed: floppy header: {s}"),
            Error::BadFile { file, why } => write!(f, "malformed: file {file}: {why}"),
            Error::BadHeader(s) => write!(f, "malformed: file header: {s}"),
            Error::NotFound(s) => write!(f, "not found: no file {s}"),
            Error::BadJob(s) => write!(f, "malformed: job: {s}"),
            Error::BadRom(s) => write!(f, "malformed: ROM: {s}"),
        }
    }
}

impl std::error::Error for Error {}
