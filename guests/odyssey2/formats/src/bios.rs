//! The 8048's internal ROM, supplied by the user like a game file.

use crate::error::{Error, Result};

/// The size of the 8048's internal program ROM.
pub const BIOS_LEN: usize = 0x400;

/// A BIOS image that passed the size check. Nothing in it is read here;
/// relift never ships or identifies a BIOS.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Bios {
    /// The image length in bytes.
    pub len: usize,
}

impl Bios {
    /// Check a BIOS image.
    ///
    /// # Errors
    ///
    /// The image is not 1024 bytes.
    pub fn check(image: &[u8]) -> Result<Bios> {
        if image.len() == BIOS_LEN {
            Ok(Bios { len: image.len() })
        } else {
            Err(Error::BiosSize(image.len()))
        }
    }
}
