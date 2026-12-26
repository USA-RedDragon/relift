//! The one error type of the CD-i readers.

use std::fmt;

/// A failure to read a disc image or a module file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input is shorter than the structure it must hold.
    TooShort(usize),
    /// The image length fits no sector layout; the length is attached.
    BadImageSize(usize),
    /// The length fits several layouts and the label does not choose.
    AmbiguousLayout(usize),
    /// A raw sector is not Mode 2; the mode byte is attached.
    UnsupportedMode(u8),
    /// A sector breaks a rule: block number and rule.
    BadSector(u32, &'static str),
    /// The disc label breaks a rule; the rule is attached.
    BadLabel(&'static str),
    /// A block size other than 2048; the size is attached.
    BadBlockSize(u32),
    /// A block number lies outside the image; the number is attached.
    SectorOutOfRange(u32),
    /// The path table breaks a rule; the rule is attached.
    BadPathTable(&'static str),
    /// A directory breaks a rule; the rule is attached.
    BadDirectory(&'static str),
    /// The path names nothing; the path is attached.
    NotFound(String),
    /// The path names a directory where a file is needed.
    NotAFile(String),
    /// The path goes through a file where a directory is needed.
    NotADirectory(String),
    /// The file cannot be extracted: path and reason.
    UnsupportedFile(String, &'static str),
    /// The file does not start with an OS-9 module; the first two bytes are attached.
    NotAModule(u16),
    /// A module breaks a rule: offset in the file and rule.
    BadModule(usize, &'static str),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(f, "malformed: {n} bytes is too short"),
            Error::BadImageSize(n) => write!(
                f,
                "malformed: {n} bytes is not a 2352, 2336 or 2048 sector image"
            ),
            Error::AmbiguousLayout(n) => {
                write!(
                    f,
                    "{n} bytes fits several sector layouts and no label decides"
                )
            }
            Error::UnsupportedMode(m) => write!(f, "unsupported raw sector mode {m}"),
            Error::BadSector(n, w) => write!(f, "sector {n}: {w}"),
            Error::BadLabel(w) => write!(f, "not a CD-i disc: {w}"),
            Error::BadBlockSize(n) => write!(f, "unsupported block size {n}"),
            Error::SectorOutOfRange(n) => write!(f, "block {n} is outside the image"),
            Error::BadPathTable(w) => write!(f, "malformed path table: {w}"),
            Error::BadDirectory(w) => write!(f, "malformed directory: {w}"),
            Error::NotFound(p) => write!(f, "{p}: not found"),
            Error::NotAFile(p) => write!(f, "{p}: not a file"),
            Error::NotADirectory(p) => write!(f, "{p}: not a directory"),
            Error::UnsupportedFile(p, reason) => write!(f, "{p}: {reason}"),
            Error::NotAModule(w) => write!(f, "not an OS-9 module: starts with {w:04X}"),
            Error::BadModule(at, w) => write!(f, "malformed module at {at:#x}: {w}"),
        }
    }
}

impl std::error::Error for Error {}
