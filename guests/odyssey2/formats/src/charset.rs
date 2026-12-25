//! The 8244/8245's character ROM, supplied by the user like a game file.

use crate::error::{Error, Result};

/// The size of the video chip's character ROM: 64 characters of 8 rows.
pub const CHARSET_LEN: usize = 0x200;

/// A character ROM image that passed the size check. Nothing in it is read
/// here; relift never ships or identifies a character ROM.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Charset {
    /// The image length in bytes.
    pub len: usize,
}

impl Charset {
    /// Check a character ROM image.
    ///
    /// # Errors
    ///
    /// The image is not 512 bytes.
    pub fn check(image: &[u8]) -> Result<Charset> {
        if image.len() == CHARSET_LEN {
            Ok(Charset { len: image.len() })
        } else {
            Err(Error::CharsetSize(image.len()))
        }
    }
}
