//! The one error type of the format readers.

use std::fmt;

/// A failure to read an Amiga image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input has no bytes.
    Empty,
    /// The input is not this format; the reason is attached.
    NotThisFormat(&'static str),
    /// The input is this format but broken; what is wrong is attached.
    Malformed(String),
    /// A valid feature this reader does not handle; which one is attached.
    Unsupported(String),
    /// A block number points outside the volume.
    BlockOutOfRange(u64),
    /// A path names nothing on the volume.
    NotFound(String),
    /// The file is an encrypted ROM; relift reads only decrypted dumps.
    EncryptedRom,
}

/// The result type of the format readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the input has no bytes"),
            Error::NotThisFormat(why) => write!(f, "not this format: {why}"),
            Error::Malformed(why) => write!(f, "malformed: {why}"),
            Error::Unsupported(what) => write!(f, "unsupported: {what}"),
            Error::BlockOutOfRange(b) => write!(f, "malformed: block {b} is outside the volume"),
            Error::NotFound(p) => write!(f, "not found: {p}"),
            Error::EncryptedRom => write!(
                f,
                "encrypted ROM: relift reads only decrypted ROM dumps; supply the decrypted file"
            ),
        }
    }
}

impl std::error::Error for Error {}
