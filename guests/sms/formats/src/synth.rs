//! Synthetic cartridge images for tests and tools; never game data.

use crate::banks::{BANK_SIZE, COPIER_HEADER};
use crate::codemasters;
use crate::header::{self, SIGNATURE};

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The ROM length.
    pub len: usize,
    /// Where to write the `TMR SEGA` header, if at all.
    pub header_at: Option<usize>,
    /// The region code (high nibble of the last header byte).
    pub region: u8,
    /// The size code (low nibble of the last header byte).
    pub size_code: u8,
    /// The version nibble.
    pub version: u8,
    /// The product code bytes at `+12..+15` (the third's high nibble is the
    /// product code's high digit, its low nibble the version).
    pub product: [u8; 3],
    /// Write the correct BIOS checksum.
    pub bios_checksum: bool,
    /// Write a Codemasters header with a correct checksum.
    pub codemasters: bool,
    /// Prepend a 512-byte copier header.
    pub copier_header: bool,
    /// `ld (nn),a` stores to write at offsets from `$0100`, one per address.
    pub stores: Vec<u16>,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 2 * BANK_SIZE,
            header_at: Some(header::OFFSETS[0]),
            region: 4,
            size_code: 0xC,
            version: 0,
            product: [0x26, 0x70, 0x00],
            bios_checksum: true,
            codemasters: false,
            copier_header: false,
            stores: Vec::new(),
        }
    }
}

/// Build an image from `spec`. Filler bytes are odd, so they never form the
/// even store opcode `$32`.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8 | 1).collect();
    for (n, addr) in spec.stores.iter().enumerate() {
        let at = 0x100 + n * 4;
        r[at] = 0x32;
        r[at + 1..at + 3].copy_from_slice(&addr.to_le_bytes());
        r[at + 3] = 0;
    }
    if spec.codemasters && spec.len >= codemasters::OFFSET + codemasters::LEN {
        let o = codemasters::OFFSET;
        let banks = (spec.len / BANK_SIZE).min(255) as u8;
        r[o] = banks;
        r[o + 1..o + 6].copy_from_slice(&[0x31, 0x08, 0x93, 0x10, 0x59]);
        r[o + 6..o + 10].fill(0);
        r[o + 10..o + 16].fill(0);
        let sum = codemasters::checksum_over(&r, usize::from(banks));
        r[o + 6..o + 8].copy_from_slice(&sum.to_le_bytes());
        r[o + 8..o + 10].copy_from_slice(&0u16.wrapping_sub(sum).to_le_bytes());
    }
    if let Some(o) = spec.header_at
        && r.len() >= o + header::LEN
    {
        r[o..o + 8].copy_from_slice(&SIGNATURE);
        r[o + 8..o + 10].fill(0);
        r[o + 10..o + 12].fill(0);
        r[o + 12] = spec.product[0];
        r[o + 13] = spec.product[1];
        r[o + 14] = (spec.product[2] & 0xF0) | (spec.version & 15);
        r[o + 15] = (spec.region << 4) | (spec.size_code & 15);
        if spec.bios_checksum
            && let Some(n) = header::size_from_code(spec.size_code)
            && let Some(sum) = header::bios_checksum(&r, o, n)
        {
            r[o + 10..o + 12].copy_from_slice(&sum.to_le_bytes());
        }
    }
    if spec.copier_header {
        let mut v = vec![0u8; COPIER_HEADER];
        v.extend_from_slice(&r);
        return v;
    }
    r
}

/// What a synthetic ColecoVision image looks like.
#[derive(Clone, Debug)]
pub struct ColecoSpec {
    /// The ROM length.
    pub len: usize,
    /// `AA 55` (title screen) when true, `55 AA` when false.
    pub title_screen: bool,
    /// The game start address.
    pub start: u16,
    /// The title text after the vectors.
    pub title: String,
}

impl Default for ColecoSpec {
    fn default() -> ColecoSpec {
        ColecoSpec {
            len: 0x2000,
            title_screen: true,
            start: 0x8040,
            title: "LINE2/LINE1/1983".to_owned(),
        }
    }
}

/// Build a ColecoVision image from `spec`. Filler bytes are odd. Images over
/// 32 KiB carry the header in the last 16 KiB bank.
#[must_use]
pub fn coleco_rom(spec: &ColecoSpec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8 | 1).collect();
    let o = crate::coleco::ColecoHeader::offset_for(spec.len);
    let end = o + crate::coleco::LEN + spec.title.len() + 1;
    if r.len() >= end {
        r[o] = if spec.title_screen { 0xAA } else { 0x55 };
        r[o + 1] = if spec.title_screen { 0x55 } else { 0xAA };
        for (i, v) in [0x7000u16, 0x7080, 0x7100, 0x7200, spec.start]
            .into_iter()
            .enumerate()
        {
            r[o + 2 + i * 2..o + 4 + i * 2].copy_from_slice(&v.to_le_bytes());
        }
        for n in 0..8usize {
            let t = 0x8100u16 + n as u16 * 0x10;
            r[o + 12 + n * 3] = 0xC3;
            r[o + 13 + n * 3..o + 15 + n * 3].copy_from_slice(&t.to_le_bytes());
        }
        r[o + 36..o + 36 + spec.title.len()].copy_from_slice(spec.title.as_bytes());
        r[o + 36 + spec.title.len()] = 0;
    }
    r
}

/// What a synthetic MSX image looks like.
#[derive(Clone, Debug)]
pub struct MsxSpec {
    /// The ROM length.
    pub len: usize,
    /// Where the `AB` header sits (`0` or `0x4000`); `None` for no header.
    pub header_at: Option<usize>,
    /// The INIT address.
    pub init: u16,
    /// The STATEMENT address.
    pub statement: u16,
    /// The DEVICE address.
    pub device: u16,
    /// The TEXT address.
    pub text: u16,
    /// `ld (nn),a` stores to write from `$0100`, one per address.
    pub stores: Vec<u16>,
}

impl Default for MsxSpec {
    fn default() -> MsxSpec {
        MsxSpec {
            len: 0x4000,
            header_at: Some(0),
            init: 0x4010,
            statement: 0,
            device: 0,
            text: 0,
            stores: Vec::new(),
        }
    }
}

/// Build an MSX image from `spec`. Filler bytes are odd, so they never form
/// the store opcode `$32` nor the header letters.
#[must_use]
pub fn msx_rom(spec: &MsxSpec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8 | 1).collect();
    for (n, addr) in spec.stores.iter().enumerate() {
        let at = 0x100 + n * 4;
        r[at] = 0x32;
        r[at + 1..at + 3].copy_from_slice(&addr.to_le_bytes());
        r[at + 3] = 0;
    }
    if let Some(o) = spec.header_at
        && r.len() >= o + crate::msx::LEN
    {
        r[o..o + 2].copy_from_slice(b"AB");
        for (i, v) in [spec.init, spec.statement, spec.device, spec.text]
            .into_iter()
            .enumerate()
        {
            r[o + 2 + i * 2..o + 4 + i * 2].copy_from_slice(&v.to_le_bytes());
        }
        r[o + 10..o + 16].fill(0);
    }
    r
}
