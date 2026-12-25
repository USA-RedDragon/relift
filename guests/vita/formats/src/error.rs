//! The one error type of the Vita format readers.

use std::fmt;

/// A failure to read a Vita file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input ends before the named structure does.
    TooShort(&'static str),
    /// The magic of the named structure is wrong.
    BadMagic(&'static str),
    /// The executable is not a decrypted dump.
    Encrypted,
    /// The structure is well formed but of a kind that is not handled.
    Unsupported(&'static str),
    /// The structure is malformed.
    Invalid(&'static str),
    /// A relocation cannot be applied; the ARM relocation code and the reason.
    Reloc(u8, &'static str),
    /// A path is not in the tree; the path is attached.
    NotFound(String),
    /// A host I/O failure; its text is attached.
    Io(String),
}

/// The result type of the Vita format readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(what) => write!(f, "truncated {what}"),
            Error::BadMagic(what) => write!(f, "bad magic in {what}"),
            Error::Encrypted => f.write_str(
                "this executable is not a decrypted dump; relift reads decrypted inputs only: supply a decrypted dump",
            ),
            Error::Unsupported(what) => write!(f, "unsupported: {what}"),
            Error::Invalid(why) => write!(f, "invalid: {why}"),
            Error::Reloc(code, why) => write!(f, "relocation {code}: {why}"),
            Error::NotFound(path) => write!(f, "{path} not found"),
            Error::Io(text) => write!(f, "i/o: {text}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<std::io::Error> for Error {
    fn from(e: std::io::Error) -> Self {
        Error::Io(e.to_string())
    }
}

impl From<relift_sfo::Error> for Error {
    fn from(e: relift_sfo::Error) -> Self {
        match e {
            relift_sfo::Error::TooShort(w) => Error::TooShort(w),
            relift_sfo::Error::BadMagic(w) => Error::BadMagic(w),
            relift_sfo::Error::Invalid(w) => Error::Invalid(w),
            _ => Error::Invalid("PARAM.SFO"),
        }
    }
}
