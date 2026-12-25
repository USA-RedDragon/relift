//! The one error type of the cartridge and BIOS readers.

use std::fmt;

use crate::board::Board;

/// A failure to read a cartridge or BIOS image.
#[derive(Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The image has no bytes.
    Empty,
    /// No board takes an image of this size.
    UnknownSize(usize),
    /// The overridden board does not take an image of this size.
    SizeMismatch {
        /// The board asked for.
        board: Board,
        /// The image size.
        len: usize,
    },
    /// A board name the reader does not know.
    UnknownBoard(String),
    /// A BIOS image that is not the 1 KiB of the 8048's internal ROM.
    BiosSize(usize),
    /// A character ROM image that is not the 512 bytes of the video chip's.
    CharsetSize(usize),
}

/// The result type of the readers.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Empty => write!(f, "malformed: the image has no bytes"),
            Error::UnknownSize(n) => write!(f, "unsupported: no board takes {n} bytes"),
            Error::SizeMismatch { board, len } => write!(
                f,
                "unsupported: board {} does not take {len} bytes",
                board.name()
            ),
            Error::UnknownBoard(s) => write!(f, "unsupported: unknown board {s:?}"),
            Error::BiosSize(n) => write!(
                f,
                "malformed: a BIOS image is 1024 bytes (the 8048's internal ROM), not {n}"
            ),
            Error::CharsetSize(n) => write!(
                f,
                "malformed: a character ROM image is 512 bytes (the 8244's), not {n}"
            ),
        }
    }
}

impl std::error::Error for Error {}
