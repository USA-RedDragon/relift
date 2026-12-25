//! Synthetic images for tests and tools; never game data.

use crate::header::{COPIER_LEN, Layout, checksum};

/// What a synthetic image's header says.
#[derive(Clone, Copy, Debug)]
pub struct Spec {
    /// Where the header goes.
    pub layout: Layout,
    /// The ROM length.
    pub len: usize,
    /// The map mode byte.
    pub map_mode: u8,
    /// The chipset byte.
    pub chipset: u8,
    /// The save RAM size byte.
    pub ram_size: u8,
    /// The region byte.
    pub region: u8,
    /// The custom chip subtype written to the extended header (maker
    /// byte `$33`) when `Some`.
    pub subtype: Option<u8>,
    /// The expansion RAM byte of the extended header.
    pub expansion_ram: u8,
}

impl Spec {
    /// A plain cartridge of `len` bytes with its header at `layout`.
    #[must_use]
    pub fn new(layout: Layout, len: usize) -> Spec {
        Spec {
            layout,
            len,
            map_mode: match layout {
                Layout::LoRom => 0x20,
                Layout::HiRom => 0x21,
                Layout::ExHiRom => 0x25,
            },
            chipset: 0x00,
            ram_size: 0,
            region: 0x01,
            subtype: None,
            expansion_ram: 0,
        }
    }
}

/// An image built from `spec`: filler bytes, a reset routine of `SEI`
/// `CLC` `XCE` at the reset vector `$8000`, and a header with a valid
/// checksum.
#[must_use]
pub fn cart(spec: Spec) -> Vec<u8> {
    let mut v: Vec<u8> = (0..spec.len).map(|i| (i % 253) as u8 | 0x01).collect();
    let at = spec.layout.header_offset();
    let reset_at = match spec.layout {
        Layout::LoRom => 0,
        Layout::HiRom => 0x8000,
        Layout::ExHiRom => 0x40_8000,
    };
    v[reset_at..reset_at + 3].copy_from_slice(&[0x78, 0x18, 0xFB]);
    let h = &mut v[at..at + 0x40];
    h[..21].copy_from_slice(b"RELIFT SYNTHETIC CART");
    h[0x15] = spec.map_mode;
    h[0x16] = spec.chipset;
    h[0x17] = (spec.len.max(1024) / 1024)
        .next_power_of_two()
        .trailing_zeros() as u8;
    h[0x18] = spec.ram_size;
    h[0x19] = spec.region;
    h[0x1A] = if spec.subtype.is_some() { 0x33 } else { 0x01 };
    h[0x1B] = 0;
    h[0x1C..0x20].copy_from_slice(&[0xFF, 0xFF, 0x00, 0x00]);
    for (i, vec) in [0x8100u16, 0x8104, 0x8108, 0x810C, 0x0000, 0x8110]
        .iter()
        .enumerate()
    {
        h[0x24 + i * 2..0x26 + i * 2].copy_from_slice(&vec.to_le_bytes());
    }
    for (i, vec) in [0x8120u16, 0x0000, 0x8124, 0x8128, 0x8000, 0x812C]
        .iter()
        .enumerate()
    {
        h[0x34 + i * 2..0x36 + i * 2].copy_from_slice(&vec.to_le_bytes());
    }
    if let Some(sub) = spec.subtype {
        let e = &mut v[at - 0x10..at];
        e[..6].copy_from_slice(b"01RLFT");
        e[6..0x0C].fill(0);
        e[0x0C] = 0;
        e[0x0D] = spec.expansion_ram;
        e[0x0E] = 0;
        e[0x0F] = sub;
    }
    let sum = checksum(&v);
    let h = &mut v[at..at + 0x40];
    h[0x1C..0x1E].copy_from_slice(&(!sum).to_le_bytes());
    h[0x1E..0x20].copy_from_slice(&sum.to_le_bytes());
    v
}

/// `image` behind a 512-byte copier header.
#[must_use]
pub fn with_copier(image: &[u8]) -> Vec<u8> {
    let mut v = vec![0u8; COPIER_LEN];
    v.extend_from_slice(image);
    v
}
