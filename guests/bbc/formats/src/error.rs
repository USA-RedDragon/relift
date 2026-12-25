//! The one error type of the media readers.

use std::fmt;

/// A failure to read a disc, tape or ROM image.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// The image is longer than any disc of its kind.
    TooLong {
        /// The image length.
        len: usize,
        /// The largest image of the kind.
        max: usize,
    },
    /// The image is not a whole number of sectors, or too short for a catalogue.
    BadSize(usize),
    /// A catalogue field is out of range.
    BadCatalogue(String),
    /// A file's sectors run past the end of the disc.
    FileOutside {
        /// The file name as `D.NAME`.
        name: String,
        /// The first sector past the file.
        end: u32,
        /// The sectors of the disc.
        sectors: u32,
    },
    /// The UEF magic is missing.
    NotUef,
    /// The gzip stream does not inflate.
    Gzip(String),
    /// A UEF chunk claims more bytes than follow it.
    ChunkTruncated {
        /// The chunk's file offset.
        at: usize,
        /// The chunk's declared length.
        len: u32,
    },
    /// A tape block is malformed.
    BadBlock {
        /// The index of the block on the tape.
        index: usize,
        /// What is wrong with it.
        why: String,
    },
    /// The ROM is not a sideways ROM image.
    BadRom(String),
    /// A side number the image does not have.
    NoSide(u8),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::TooLong { len, max } => {
                write!(f, "malformed: {len} bytes, the largest image is {max}")
            }
            Error::BadSize(n) => write!(f, "malformed: {n} bytes is not a disc image"),
            Error::BadCatalogue(s) => write!(f, "malformed: catalogue: {s}"),
            Error::FileOutside { name, end, sectors } => write!(
                f,
                "malformed: {name} ends at sector {end}, the disc has {sectors}"
            ),
            Error::NotUef => write!(f, "malformed: no UEF File! magic"),
            Error::Gzip(s) => write!(f, "malformed: gzip: {s}"),
            Error::ChunkTruncated { at, len } => write!(
                f,
                "malformed: the chunk at {at} declares {len} bytes past the end"
            ),
            Error::BadBlock { index, why } => write!(f, "malformed: tape block {index}: {why}"),
            Error::BadRom(s) => write!(f, "malformed: sideways ROM: {s}"),
            Error::NoSide(s) => write!(f, "unsupported: the image has no side {s}"),
        }
    }
}

impl std::error::Error for Error {}
