//! Synthetic cartridge images for tests and tools; never game data.

use crate::footer::{JMPF, LEN, sum};

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The image length.
    pub len: usize,
    /// The far jump's offset.
    pub entry_offset: u16,
    /// The far jump's segment.
    pub entry_segment: u16,
    /// The first footer byte; `0xEA` unless a test breaks it.
    pub jump: u8,
    /// The maintenance byte.
    pub maintenance: u8,
    /// The publisher id.
    pub publisher: u8,
    /// The color byte.
    pub color: u8,
    /// The game id.
    pub game_id: u8,
    /// The version byte.
    pub version: u8,
    /// The ROM size code.
    pub rom_size: u8,
    /// The save code.
    pub save: u8,
    /// The flags byte.
    pub flags: u8,
    /// The mapper byte.
    pub mapper: u8,
    /// Store a wrong checksum.
    pub bad_checksum: bool,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 128 * 1024,
            entry_offset: 0x0000,
            entry_segment: 0x4000,
            jump: JMPF,
            maintenance: 0,
            publisher: 0xFF,
            color: 1,
            game_id: 0x42,
            version: 0x80,
            rom_size: 0x00,
            save: 0x10,
            flags: 0x04,
            mapper: 0x00,
            bad_checksum: false,
        }
    }
}

/// Build an image from `spec`: each 64 KiB bank starts with its own index
/// byte and the rest is a pattern, then the footer and its checksum.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8).collect();
    for (i, bank) in r.chunks_mut(0x1_0000).enumerate() {
        bank[0] = i as u8;
    }
    if r.len() < LEN {
        return r;
    }
    let n = r.len();
    let f = &mut r[n - LEN..];
    f[0] = spec.jump;
    f[1..3].copy_from_slice(&spec.entry_offset.to_le_bytes());
    f[3..5].copy_from_slice(&spec.entry_segment.to_le_bytes());
    f[5] = spec.maintenance;
    f[6] = spec.publisher;
    f[7] = spec.color;
    f[8] = spec.game_id;
    f[9] = spec.version;
    f[10] = spec.rom_size;
    f[11] = spec.save;
    f[12] = spec.flags;
    f[13] = spec.mapper;
    let mut c = sum(&r[..n - 2]);
    if spec.bad_checksum {
        c = c.wrapping_add(1);
    }
    r[n - 2..].copy_from_slice(&c.to_le_bytes());
    r
}
