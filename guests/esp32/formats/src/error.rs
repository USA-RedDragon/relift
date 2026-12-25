//! The one error type of the firmware readers.

use std::fmt;

/// A failure to read an ESP32 firmware file.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The input ends before `what` is complete: `need` bytes, `have` there.
    TooShort {
        /// What was being read.
        what: &'static str,
        /// The bytes it needs.
        need: usize,
        /// The bytes there are.
        have: usize,
    },
    /// The image does not start with the magic byte `0xE9`.
    BadImageMagic(u8),
    /// The header names more than 16 segments.
    TooManySegments(u8),
    /// The stored XOR checksum differs from the computed one.
    BadChecksum {
        /// The byte in the image.
        stored: u8,
        /// The XOR of the segment data seeded with `0xEF`.
        computed: u8,
    },
    /// The appended SHA-256 differs from the digest of the image.
    BadSha256,
    /// A partition table entry at `index` has neither magic.
    BadPartitionMagic {
        /// The entry number.
        index: usize,
        /// The 16-bit magic found.
        magic: u16,
    },
    /// The MD5 entry does not match the entries before it.
    BadPartitionMd5,
    /// The partition table has no end marker within `0xC00` bytes.
    PartitionTableUnterminated,
    /// The data is not a plain image: flash encryption, or not ESP32 firmware.
    NotPlain(String),
    /// The input is not a kind of file this crate reads.
    Unknown,
}

/// The result type of the firmware readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort { what, need, have } => {
                write!(f, "malformed: {what} needs {need} bytes, {have} there")
            }
            Error::BadImageMagic(b) => {
                write!(f, "malformed: image magic is 0x{b:02X}, not 0xE9")
            }
            Error::TooManySegments(n) => write!(f, "malformed: {n} segments, at most 16"),
            Error::BadChecksum { stored, computed } => write!(
                f,
                "malformed: checksum 0x{stored:02X} stored, 0x{computed:02X} computed"
            ),
            Error::BadSha256 => write!(f, "malformed: appended SHA-256 does not match"),
            Error::BadPartitionMagic { index, magic } => write!(
                f,
                "malformed: partition entry {index} has magic 0x{magic:04X}"
            ),
            Error::BadPartitionMd5 => write!(f, "malformed: partition table MD5 does not match"),
            Error::PartitionTableUnterminated => {
                write!(f, "malformed: partition table has no end marker")
            }
            Error::NotPlain(why) => write!(
                f,
                "not a plain image: {why}; relift reads decrypted images only"
            ),
            Error::Unknown => write!(
                f,
                "unsupported: not an ESP32 app image, bootloader, partition table, flash dump or ELF"
            ),
        }
    }
}

impl std::error::Error for Error {}

pub(crate) fn need(what: &'static str, data: &[u8], need: usize) -> Result<()> {
    if data.len() < need {
        return Err(Error::TooShort {
            what,
            need,
            have: data.len(),
        });
    }
    Ok(())
}

pub(crate) fn u16le(d: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([d[at], d[at + 1]])
}

pub(crate) fn u32le(d: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([d[at], d[at + 1], d[at + 2], d[at + 3]])
}

pub(crate) fn cstr(d: &[u8]) -> String {
    let end = d.iter().position(|&b| b == 0).unwrap_or(d.len());
    String::from_utf8_lossy(&d[..end]).into_owned()
}
