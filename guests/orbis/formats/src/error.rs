//! The one error type of the PS4 and PS5 file readers.

use std::fmt;

/// A failure to read a PS4 or PS5 file.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// A SELF or SPRX container with an encrypted segment, or one handed to
    /// the plain ELF reader: relift reads decrypted files only.
    Encrypted,
    /// The bytes are not a Sony ELF64: the message says what is wrong.
    Format(String),
    /// A `param.sfo` that does not parse.
    Sfo(String),
    /// A `param.json` that does not parse.
    Json(String),
    /// A field or table lies outside the file or the loaded segments.
    Range {
        /// What was being read.
        what: &'static str,
        /// Offset or address of the first byte wanted.
        offset: u64,
        /// Number of bytes wanted.
        len: u64,
    },
}

pub(crate) fn format<T>(m: impl Into<String>) -> Result<T> {
    Err(Error::Format(m.into()))
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Encrypted => write!(
                f,
                "this is a signed SELF or SPRX container: relift reads decrypted ELF files only"
            ),
            Error::Format(m) => write!(f, "not a PS4 or PS5 ELF: {m}"),
            Error::Sfo(m) => write!(f, "param.sfo: {m}"),
            Error::Json(m) => write!(f, "param.json: {m}"),
            Error::Range { what, offset, len } => {
                write!(f, "{what}: {len} bytes at {offset:#x} run past the end")
            }
        }
    }
}

impl std::error::Error for Error {}

/// The result type of the PS4 and PS5 file readers.
pub type Result<T> = std::result::Result<T, Error>;
