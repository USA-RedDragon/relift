//! The BIOS image: supplied by the user, checked by size only.

use crate::error::{Error, Result};

/// The size of the 5200 BIOS in bytes.
pub const BIOS_LEN: usize = 2048;

/// Check that `image` has the size of a BIOS.
///
/// # Errors
///
/// The image is empty or not [`BIOS_LEN`] bytes.
pub fn check_bios(image: &[u8]) -> Result<()> {
    if image.is_empty() {
        return Err(Error::Empty);
    }
    if image.len() != BIOS_LEN {
        return Err(Error::BadBios(image.len()));
    }
    Ok(())
}
