//! The one error type of the XEX2 reader.

use std::fmt;

/// A failure to read, load or build an XEX2 file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The bytes are not a usable XEX2: the message says what is wrong.
    Format(String),
    /// A field or table lies outside the file or its section.
    Range {
        /// What was being read.
        what: &'static str,
        /// Offset of the first byte wanted.
        offset: u64,
        /// Number of bytes wanted.
        len: u64,
    },
    /// The file is encrypted; relift reads decrypted inputs only.
    Encrypted {
        /// The encryption type field (0 is none).
        kind: u16,
    },
    /// The file uses compression other than none or basic.
    Compressed {
        /// The compression type field (2 is normal/LZX, 3 is delta).
        kind: u16,
    },
    /// The PE basefile is malformed.
    Pe(String),
}

pub(crate) fn format<T>(m: impl Into<String>) -> Result<T> {
    Err(Error::Format(m.into()))
}

pub(crate) fn pe<T>(m: impl Into<String>) -> Result<T> {
    Err(Error::Pe(m.into()))
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Format(m) => write!(f, "malformed XEX2: {m}"),
            Error::Range { what, offset, len } => {
                write!(f, "{what}: {len} bytes at {offset:#x} run past the end")
            }
            Error::Encrypted { kind } => write!(
                f,
                "the XEX is encrypted (type {kind}): relift reads only decrypted inputs, so the XEX must be decrypted and decompressed first by an outside tool"
            ),
            Error::Compressed { kind } => write!(
                f,
                "the XEX uses {} compression (type {kind}): relift reads only uncompressed or basic-compressed inputs, so the XEX must be decrypted and decompressed first by an outside tool",
                match kind {
                    2 => "normal (LZX)",
                    3 => "delta",
                    _ => "unknown",
                }
            ),
            Error::Pe(m) => write!(f, "malformed PE basefile: {m}"),
        }
    }
}

impl std::error::Error for Error {}

/// The result type of the XEX2 reader.
pub type Result<T> = std::result::Result<T, Error>;
