//! System cards: supplied by the user, checked by size only.

use crate::error::{Error, Result};

/// The size of a system card image in bytes.
pub const SYSCARD_LEN: usize = 262_144;

/// Check that `image` has the size of a system card.
///
/// # Errors
///
/// The image is empty or not [`SYSCARD_LEN`] bytes.
pub fn check_syscard(image: &[u8]) -> Result<()> {
    if image.is_empty() {
        return Err(Error::Empty);
    }
    if image.len() != SYSCARD_LEN {
        return Err(Error::Unsupported(format!(
            "a system card is {SYSCARD_LEN} bytes, not {}",
            image.len()
        )));
    }
    Ok(())
}
