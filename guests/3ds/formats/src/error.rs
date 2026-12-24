//! The one error type of the 3DS format readers.

use std::fmt;

/// A failure to read a 3DS file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// A structure ends before its fixed part does.
    TooShort {
        /// What was being read.
        what: &'static str,
        /// The length that was given.
        len: usize,
    },
    /// A table or file lies outside its container.
    Range {
        /// What was being read.
        what: &'static str,
        /// Offset of the first byte wanted.
        offset: u64,
        /// Number of bytes wanted.
        len: u64,
        /// Length of the container.
        file_len: usize,
    },
    /// The magic of a structure is wrong.
    BadMagic(&'static str),
    /// The NCCH is not marked NoCrypto. Decryption is not implemented.
    Encrypted,
    /// The NCCH is marked NoCrypto but the named region reads as ciphertext.
    LooksEncrypted(&'static str),
    /// A reverse-LZ stream does not decode.
    Lz(&'static str),
    /// A structure is inconsistent.
    Malformed(&'static str),
    /// A structure is valid but outside what is read.
    Unsupported(&'static str),
}

/// The result type of the 3DS format readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort { what, len } => {
                write!(f, "malformed: {what} is cut short at {len} bytes")
            }
            Error::Range {
                what,
                offset,
                len,
                file_len,
            } => write!(
                f,
                "malformed: {what} at {offset:#x} for {len:#x} bytes is outside the {file_len}-byte container"
            ),
            Error::BadMagic(what) => write!(f, "malformed: {what} has the wrong magic"),
            Error::Encrypted => f.write_str(
                "this NCCH is encrypted (flags[7] does not have the NoCrypto bit 0x4); relift reads decrypted dumps only: supply a decrypted dump",
            ),
            Error::LooksEncrypted(what) => write!(
                f,
                "the {what} of this NCCH reads as ciphertext although the NoCrypto flag is set; relift reads decrypted dumps only: supply a decrypted dump"
            ),
            Error::Lz(what) => write!(f, "malformed: reverse LZ: {what}"),
            Error::Malformed(what) => write!(f, "malformed: {what}"),
            Error::Unsupported(what) => write!(f, "unsupported: {what}"),
        }
    }
}

impl std::error::Error for Error {}
