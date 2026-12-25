//! Synthetic cartridge images for tests and tools; never game data.

use crate::header::{HEADER_FROM_END, TITLE_LEN, VECTORS};

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The image length.
    pub len: usize,
    /// The title bytes, at most 20 (Shift-JIS).
    pub title: Vec<u8>,
    /// The maker code.
    pub maker: [u8; 2],
    /// The game code.
    pub game_code: [u8; 4],
    /// The version byte.
    pub version: u8,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 64 * 1024,
            title: b"SYNTH TEST".to_vec(),
            maker: *b"ZZ",
            game_code: *b"VSYN",
            version: 0,
        }
    }
}

/// The V810 encoding of `jr disp26` at `from` to `to`.
#[must_use]
pub fn jr(from: u32, to: u32) -> [u8; 4] {
    let d = to.wrapping_sub(from) & 0x03FF_FFFE;
    let hi = (0x2Au16 << 10) | ((d >> 16) as u16 & 0x3FF);
    let lo = d as u16;
    let mut b = [0u8; 4];
    b[..2].copy_from_slice(&hi.to_le_bytes());
    b[2..].copy_from_slice(&lo.to_le_bytes());
    b
}

/// Build an image from `spec`: a pattern filler, the header, and in every
/// vector slot a `jr` to the start of the ROM.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8).collect();
    if r.len() < HEADER_FROM_END {
        return r;
    }
    let h = r.len() - HEADER_FROM_END;
    r[h..h + TITLE_LEN].fill(0x20);
    let n = spec.title.len().min(TITLE_LEN);
    r[h..h + n].copy_from_slice(&spec.title[..n]);
    r[h + 0x14..h + 0x19].fill(0);
    r[h + 0x19..h + 0x1B].copy_from_slice(&spec.maker);
    r[h + 0x1B..h + 0x1F].copy_from_slice(&spec.game_code);
    r[h + 0x1F] = spec.version;
    let len = r.len();
    for v in &VECTORS {
        let at = len - (0x1_0000_0000u64 - u64::from(v.address)) as usize;
        let start = (0x1_0000_0000u64 - len as u64) as u32;
        r[at..at + 16].fill(0);
        r[at..at + 4].copy_from_slice(&jr(v.address, start));
    }
    r
}
