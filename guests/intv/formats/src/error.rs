//! The one error type of the cartridge readers.

use std::fmt;

/// A failure to read a cartridge image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// A BIN image of an odd number of bytes.
    OddLength(usize),
    /// A BIN image too large for the default map and no CFG to place it.
    NeedsCfg(usize),
    /// A CFG line that does not parse.
    Cfg {
        /// The line number, from 1.
        line: usize,
        /// What is wrong.
        msg: String,
    },
    /// A CFG mapping that reads past the end of the BIN image.
    MappingPastEnd {
        /// The first word offset of the mapping.
        lo: u32,
        /// The last word offset of the mapping.
        hi: u32,
        /// The words in the image.
        words: usize,
    },
    /// A .ROM or LUIGI image that ends early.
    Truncated(&'static str),
    /// A .ROM header whose segment count and its complement disagree.
    BadHeader(&'static str),
    /// A segment whose last page is before its first.
    Backwards {
        /// The first 256-word page.
        lo: u8,
        /// The last 256-word page.
        hi: u8,
    },
    /// A checksum that does not match.
    Checksum {
        /// What it covers.
        what: String,
        /// The value in the file.
        stored: u32,
        /// The value computed.
        computed: u32,
    },
    /// An encrypted LUIGI file: relift reads decrypted inputs only.
    Encrypted,
    /// A LUIGI version relift does not know.
    UnknownVersion(u8),
    /// A LUIGI data hunk with a reserved start byte.
    ReservedHunk(u8),
    /// A LUIGI tables block of the wrong size or a second one.
    BadTables(String),
}

/// The result type of the cartridge readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::OddLength(n) => {
                write!(f, "malformed: a BIN image of {n} bytes is not whole words")
            }
            Error::NeedsCfg(n) => write!(
                f,
                "unsupported: {n} words do not fit the default map; give the image's CFG"
            ),
            Error::Cfg { line, msg } => write!(f, "malformed: CFG line {line}: {msg}"),
            Error::MappingPastEnd { lo, hi, words } => write!(
                f,
                "malformed: CFG maps words ${lo:04X}-${hi:04X} of a {words}-word image"
            ),
            Error::Truncated(what) => write!(f, "malformed: the image ends inside the {what}"),
            Error::BadHeader(what) => write!(f, "malformed: {what}"),
            Error::Backwards { lo, hi } => {
                write!(
                    f,
                    "malformed: segment ${lo:02X}00-${hi:02X}FF runs backwards"
                )
            }
            Error::Checksum {
                what,
                stored,
                computed,
            } => write!(
                f,
                "malformed: {what} checksum is {stored:#x}, the data gives {computed:#x}"
            ),
            Error::Encrypted => write!(
                f,
                "unsupported: the LUIGI file is encrypted; relift reads decrypted images only"
            ),
            Error::UnknownVersion(v) => write!(f, "unsupported: LUIGI version {v}"),
            Error::ReservedHunk(b) => {
                write!(
                    f,
                    "malformed: LUIGI data hunk uses reserved start byte {b:#04x}"
                )
            }
            Error::BadTables(s) => write!(f, "malformed: LUIGI tables: {s}"),
        }
    }
}

impl std::error::Error for Error {}
