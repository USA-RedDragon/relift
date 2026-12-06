//! The one error type of the RPX reader.

use std::fmt;

/// A failure to read or load an RPX or RPL file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The bytes are not an RPX or RPL: the message says what is wrong.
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
    /// A deflated section does not inflate to the size it announces.
    Inflate {
        /// Index of the section.
        section: usize,
        /// Why not.
        why: String,
    },
    /// A section's CRC32 differs from the file's CRC table.
    Crc {
        /// Index of the section.
        section: usize,
        /// The table's value.
        expected: u32,
        /// The value of the section's bytes.
        actual: u32,
    },
    /// A relocation cannot be applied.
    Reloc {
        /// Address of the word.
        at: u32,
        /// ELF relocation type.
        kind: u32,
        /// Why not.
        why: String,
    },
}

pub(crate) fn format<T>(m: impl Into<String>) -> Result<T> {
    Err(Error::Format(m.into()))
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Format(m) => write!(f, "malformed RPX: {m}"),
            Error::Range { what, offset, len } => {
                write!(f, "{what}: {len} bytes at {offset:#x} run past the end")
            }
            Error::Inflate { section, why } => {
                write!(f, "section {section} does not inflate: {why}")
            }
            Error::Crc {
                section,
                expected,
                actual,
            } => write!(
                f,
                "section {section}: CRC32 {actual:#010x} but the file's table says {expected:#010x}"
            ),
            Error::Reloc { at, kind, why } => {
                write!(f, "relocation type {kind} at {at:#010x}: {why}")
            }
        }
    }
}

impl std::error::Error for Error {}

/// The result type of the RPX reader.
pub type Result<T> = std::result::Result<T, Error>;
