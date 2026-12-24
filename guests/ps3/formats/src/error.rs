//! The one error type of the PS3 executable reader.

use std::fmt;

/// A failure to read a PS3 executable.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// A signed or encrypted container (`SCE\0`: SELF, SPRX): relift reads decrypted ELF files only.
    Encrypted,
    /// The bytes are not a PPU ELF (or SPU ELF): the message says what is wrong.
    Format(String),
    /// A `PARAM.SFO` that does not parse: the message says what is wrong.
    Sfo(String),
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
                "this is a signed SELF or SPRX container (SCE magic): decrypt it to an ELF first"
            ),
            Error::Format(m) => write!(f, "not a PS3 ELF: {m}"),
            Error::Sfo(m) => write!(f, "PARAM.SFO: {m}"),
            Error::Range { what, offset, len } => {
                write!(f, "{what}: {len} bytes at {offset:#x} run past the end")
            }
        }
    }
}

impl std::error::Error for Error {}

/// The result type of the PS3 executable reader.
pub type Result<T> = std::result::Result<T, Error>;
