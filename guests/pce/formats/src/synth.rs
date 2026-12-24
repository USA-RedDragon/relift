//! Synthetic images for tests and tools; never game data.

use crate::card::{BANK_SIZE, COPIER_LEN};

/// A card of `banks` 8 KiB banks. Bank 0 ends in a vector table whose five
/// vectors point into `$E000-$FFFF`, and every bank starts with its number.
#[must_use]
pub fn card(banks: usize) -> Vec<u8> {
    let mut v: Vec<u8> = (0..banks * BANK_SIZE)
        .map(|i| (i % 251) as u8 | 0x01)
        .collect();
    for b in 0..banks {
        v[b * BANK_SIZE] = b as u8;
    }
    let at = BANK_SIZE - 10;
    for (n, target) in [0xE100u16, 0xE200, 0xE300, 0xE400, 0xE000]
        .iter()
        .enumerate()
    {
        v[at + n * 2..at + n * 2 + 2].copy_from_slice(&target.to_le_bytes());
    }
    v
}

/// `image` with every byte's bits in reverse order.
#[must_use]
pub fn reversed(image: &[u8]) -> Vec<u8> {
    image.iter().map(|b| b.reverse_bits()).collect()
}

/// `image` behind a 512-byte copier header.
#[must_use]
pub fn with_copier(image: &[u8]) -> Vec<u8> {
    let mut v = vec![0u8; COPIER_LEN];
    v.extend_from_slice(image);
    v
}
