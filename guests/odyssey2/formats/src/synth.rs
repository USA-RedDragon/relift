//! Synthetic images for tests and tools; never game data.

/// An image of `len` bytes whose every byte encodes its own page and offset.
#[must_use]
pub fn image(len: usize) -> Vec<u8> {
    (0..len).map(|i| (i * 7 + i / 256) as u8 | 0x01).collect()
}
