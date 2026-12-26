//! The one error type of the NE reader.

use std::fmt;

/// A failure to read an NE file or one of its tables.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The file is shorter than the 64-byte MZ header.
    TooShort(usize),
    /// The file does not start with `MZ`.
    NotMz,
    /// `e_lfanew` points past the end of the file or inside the MZ header.
    NewHeaderOutOfRange(u32),
    /// The new header does not start with `NE`.
    NotNe([u8; 2]),
    /// A table runs past the end of the file.
    Truncated(&'static str),
    /// The tables in the header are out of their fixed order.
    TableOrder(&'static str),
    /// A segment's data runs past the end of the file.
    SegmentOutOfRange(u16),
    /// A segment's relocation records run past the end of the file.
    RelocsOutOfRange(u16),
    /// A relocation record names a source kind the format does not define.
    RelocSource {
        /// The segment, from 1.
        segment: u16,
        /// The source byte.
        source: u8,
    },
    /// A relocation record has flag bits the format does not define.
    RelocFlags {
        /// The segment, from 1.
        segment: u16,
        /// The flag byte.
        flags: u8,
    },
    /// A relocation chain leaves the segment or loops.
    BadChain {
        /// The offset of the link that is out of place.
        at: u16,
    },
    /// An iterated segment's record runs past its data.
    BadIteration(u16),
    /// A moveable entry lacks the `INT 3Fh` bytes.
    BadMoveableEntry(u16),
    /// The entry table names more than 65535 ordinals.
    TooManyEntries,
    /// A name table string has no room for its ordinal.
    BadName(&'static str),
    /// A module reference or imported name offset is outside its table.
    BadImport(u16),
    /// A resource or its name runs past the end of the file or table.
    BadResource(&'static str),
    /// A resource's payload is malformed: the resource kind and what is wrong.
    BadPayload {
        /// The kind of resource, such as `menu`.
        kind: &'static str,
        /// What is wrong, such as `truncated`.
        what: &'static str,
    },
}

/// The result of reading NE data.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => write!(f, "{n} bytes is shorter than an MZ header"),
            Error::NotMz => f.write_str("no MZ signature"),
            Error::NewHeaderOutOfRange(o) => write!(f, "new header offset {o:#x} is out of range"),
            Error::NotNe(s) => write!(f, "new header signature {s:02x?} is not NE"),
            Error::Truncated(t) => write!(f, "the {t} runs past the end of the file"),
            Error::TableOrder(t) => write!(f, "the {t} is out of order in the header"),
            Error::SegmentOutOfRange(s) => write!(f, "segment {s} runs past the end of the file"),
            Error::RelocsOutOfRange(s) => {
                write!(
                    f,
                    "the relocations of segment {s} run past the end of the file"
                )
            }
            Error::RelocSource { segment, source } => {
                write!(
                    f,
                    "segment {segment}: unknown relocation source {source:#x}"
                )
            }
            Error::RelocFlags { segment, flags } => {
                write!(f, "segment {segment}: unknown relocation flags {flags:#x}")
            }
            Error::BadChain { at } => write!(f, "relocation chain link at {at:#x} is out of place"),
            Error::BadIteration(s) => write!(f, "iterated data of segment {s} is malformed"),
            Error::BadMoveableEntry(o) => write!(f, "moveable entry {o} has no INT 3Fh"),
            Error::TooManyEntries => f.write_str("the entry table names more than 65535 ordinals"),
            Error::BadName(t) => write!(f, "a string of the {t} has no ordinal"),
            Error::BadImport(o) => write!(f, "import offset {o:#x} is out of range"),
            Error::BadResource(w) => write!(f, "resource {w} is out of range"),
            Error::BadPayload { kind, what } => write!(f, "{kind} resource: {what}"),
        }
    }
}

impl std::error::Error for Error {}
