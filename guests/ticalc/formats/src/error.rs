//! The one error type of the TI file and ROM readers.

use std::fmt;

/// A failure to read a TI calculator file or ROM dump.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input has no bytes.
    Empty,
    /// The input starts with no signature the reader knows.
    UnknownSignature,
    /// A signature of a calculator family the reader does not take.
    UnsupportedModel(&'static str),
    /// The input ends before `what` is complete.
    Truncated(&'static str),
    /// A field has a value the format does not allow.
    Malformed(String),
    /// An Intel-hex record whose checksum does not match.
    BadRecord {
        /// The 1-based line of the record.
        line: usize,
    },
    /// An Intel-hex line that is not a record.
    BadHex {
        /// The 1-based line.
        line: usize,
    },
    /// A stored checksum that does not match the bytes.
    Checksum {
        /// The part the checksum covers.
        what: &'static str,
        /// The value in the file.
        stored: u16,
        /// The value computed.
        computed: u16,
    },
    /// A model name the reader does not know.
    UnknownModel(String),
    /// A ROM image whose size no model has.
    UnknownSize(usize),
    /// The model override does not take an image of this size.
    SizeMismatch {
        /// The model asked for.
        model: String,
        /// The image size.
        len: usize,
    },
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the input has no bytes"),
            Error::UnknownSignature => write!(f, "unsupported: no known TI file signature"),
            Error::UnsupportedModel(m) => write!(f, "unsupported: {m} files are not read"),
            Error::Truncated(w) => write!(f, "malformed: the input ends inside {w}"),
            Error::Malformed(s) => write!(f, "malformed: {s}"),
            Error::BadRecord { line } => {
                write!(f, "malformed: hex record checksum wrong on line {line}")
            }
            Error::BadHex { line } => write!(f, "malformed: not a hex record on line {line}"),
            Error::Checksum {
                what,
                stored,
                computed,
            } => write!(
                f,
                "malformed: {what} checksum is {stored:#06x}, the bytes sum to {computed:#06x}"
            ),
            Error::UnknownModel(s) => write!(f, "unsupported: unknown model {s:?}"),
            Error::UnknownSize(n) => write!(f, "unsupported: no model has a {n}-byte ROM"),
            Error::SizeMismatch { model, len } => {
                write!(f, "unsupported: model {model} does not take {len} bytes")
            }
        }
    }
}

impl std::error::Error for Error {}
