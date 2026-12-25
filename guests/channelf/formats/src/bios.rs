//! The console's PSU ROMs, supplied by the user like a game file.

use crate::error::{Error, Result};

/// The size of one PSU ROM.
pub const PSU_LEN: usize = 0x400;

/// A BIOS image that passed the size check. Nothing in it is read here;
/// relift never ships or identifies a BIOS.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Bios {
    /// How many 1 KiB PSU ROMs the image holds (1 or 2).
    pub psus: usize,
}

impl Bios {
    /// Check a BIOS image: one PSU ROM or both, concatenated.
    ///
    /// # Errors
    ///
    /// The image is neither 1024 nor 2048 bytes.
    pub fn check(image: &[u8]) -> Result<Bios> {
        match image.len() {
            PSU_LEN => Ok(Bios { psus: 1 }),
            n if n == 2 * PSU_LEN => Ok(Bios { psus: 2 }),
            n => Err(Error::BiosSize(n)),
        }
    }
}
