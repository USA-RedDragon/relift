//! The one error type of the PSP format readers.

use std::fmt;

/// A failure to read a PSP file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input ends before the named structure does.
    TooShort(&'static str),
    /// The magic of the named structure is wrong.
    BadMagic(&'static str),
    /// The file starts with `~PSP`: an encrypted executable. relift never
    /// decrypts; the caller reports the file and stops.
    Encrypted,
    /// The file starts with `~SCE`: the wrapper around a signed executable,
    /// which holds an encrypted `~PSP` image.
    SceWrapper,
    /// The structure is well formed but of a kind that is not handled.
    Unsupported(&'static str),
    /// The structure is malformed.
    Invalid(&'static str),
    /// A path is not in the tree; the path is attached.
    NotFound(String),
    /// A host I/O failure; its text is attached.
    Io(String),
}

/// The result type of the PSP format readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(what) => write!(f, "truncated {what}"),
            Error::BadMagic(what) => write!(f, "bad magic in {what}"),
            Error::Encrypted => f.write_str(
                "encrypted executable (~PSP header); relift reads decrypted inputs only",
            ),
            Error::SceWrapper => f.write_str(
                "~SCE wrapper around an encrypted executable; relift reads decrypted inputs only",
            ),
            Error::Unsupported(what) => write!(f, "unsupported: {what}"),
            Error::Invalid(why) => write!(f, "invalid: {why}"),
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
