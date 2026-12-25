//! Synthetic images for tests and tools; never game data.

/// An image of `banks` 16 KiB banks whose every byte encodes its own
/// offset, with the reset, NMI and IRQ vectors written at the end.
#[must_use]
pub fn image(len: usize, nmi: u16, reset: u16, irq: u16) -> Vec<u8> {
    let mut rom: Vec<u8> = (0..len).map(|i| (i * 7 + i / 256) as u8 | 0x01).collect();
    let end = len - 6;
    for (i, v) in [nmi, reset, irq].into_iter().enumerate() {
        rom[end + 2 * i..end + 2 * i + 2].copy_from_slice(&v.to_le_bytes());
    }
    rom
}
