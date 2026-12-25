//! The one error type of the 3DO readers.

use std::fmt;

/// A failure to read a disc image or an executable header.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input is shorter than the structure it must hold.
    TooShort(usize),
    /// The image length fits neither layout; the length is attached.
    BadImageSize(usize),
    /// A raw sector is not Mode 1; the mode byte is attached.
    UnsupportedMode(u8),
    /// The label breaks a rule; the rule is attached.
    BadLabel(&'static str),
    /// A block size other than 2048; the size is attached.
    BadBlockSize(u32),
    /// A block number lies outside the image; the number is attached.
    SectorOutOfRange(u32),
    /// A directory breaks a rule; the rule is attached.
    BadDirectory(&'static str),
    /// The path names nothing; the path is attached.
    NotFound(String),
    /// The path names a directory where a file is needed.
    NotAFile(String),
    /// The path goes through a file where a directory is needed.
    NotADirectory(String),
    /// The file is under 128 bytes; the length is attached.
    AifTooShort(usize),
    /// A header word breaks a rule: word index, rule, word.
    AifBadWord(usize, &'static str, u32),
    /// The declared sizes need more bytes than the file has: needed, had.
    AifSizeMismatch(u64, usize),
}

/// The result type of the disc reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(f, "malformed: {n} bytes is too short"),
            Error::BadImageSize(n) => {
                write!(f, "malformed: {n} bytes is not a 2048 or raw 2352 image")
            }
            Error::UnsupportedMode(m) => write!(f, "unsupported raw sector mode {m}"),
            Error::BadLabel(w) => write!(f, "not an Opera volume: {w}"),
            Error::BadBlockSize(n) => write!(f, "unsupported block size {n}"),
            Error::SectorOutOfRange(n) => write!(f, "block {n} is outside the image"),
            Error::BadDirectory(w) => write!(f, "malformed directory: {w}"),
            Error::NotFound(p) => write!(f, "{p}: not found"),
            Error::NotAFile(p) => write!(f, "{p}: not a file"),
            Error::NotADirectory(p) => write!(f, "{p}: not a directory"),
            Error::AifTooShort(n) => {
                write!(f, "malformed: {n} bytes is shorter than an AIF header")
            }
            Error::AifBadWord(i, w, v) => write!(f, "malformed AIF: word {i} {v:08X}: {w}"),
            Error::AifSizeMismatch(need, have) => {
                write!(f, "malformed AIF: sizes need {need} bytes, file has {have}")
            }
        }
    }
}

impl std::error::Error for Error {}
