//! Synthetic images for tests and tools; never game data.

use crate::image::{HEADER_AT, HEADER_MARKER};

/// A cartridge ROM of `len` bytes; the header marker is written when
/// `marker` is set.
pub fn rom(len: usize, marker: bool) -> Vec<u8> {
    let mut v: Vec<u8> = (0..len).map(|i| (i % 253) as u8).collect();
    if marker && len >= HEADER_AT + HEADER_MARKER.len() {
        v[HEADER_AT..HEADER_AT + HEADER_MARKER.len()].copy_from_slice(HEADER_MARKER);
    }
    v
}

/// An ABS image with `text` and `data` bytes entered at `start`; `long`
/// picks the `$601B` header.
pub fn abs(long: bool, text: u32, data: u32, start: u32) -> Vec<u8> {
    let mut v = vec![0x60, if long { 0x1B } else { 0x1A }];
    v.extend(text.to_be_bytes());
    v.extend(data.to_be_bytes());
    v.extend(16u32.to_be_bytes());
    v.extend(0u32.to_be_bytes());
    v.extend(0u32.to_be_bytes());
    v.extend(start.to_be_bytes());
    v.extend(0u16.to_be_bytes());
    if long {
        v.extend((start + text).to_be_bytes());
        v.extend((start + text + data).to_be_bytes());
    }
    v.extend((0..text + data).map(|i| (i % 11) as u8));
    v
}

/// A COFF image with one `.text` section of `size` bytes at `address`,
/// entered at `entry`.
pub fn coff(address: u32, size: u32, entry: u32) -> Vec<u8> {
    let mut v = Vec::new();
    v.extend(0x0150u16.to_be_bytes());
    v.extend(1u16.to_be_bytes());
    v.extend(0u32.to_be_bytes());
    v.extend(0u32.to_be_bytes());
    v.extend(0u32.to_be_bytes());
    v.extend(28u16.to_be_bytes());
    v.extend(0x0003u16.to_be_bytes());
    let mut opt = vec![0u8; 28];
    opt[0..2].copy_from_slice(&0x010Bu16.to_be_bytes());
    opt[16..20].copy_from_slice(&entry.to_be_bytes());
    v.extend(opt);
    let mut sec = vec![0u8; 40];
    sec[..5].copy_from_slice(b".text");
    sec[12..16].copy_from_slice(&address.to_be_bytes());
    sec[16..20].copy_from_slice(&size.to_be_bytes());
    sec[20..24].copy_from_slice(&(20u32 + 28 + 40).to_be_bytes());
    sec[36..40].copy_from_slice(&0x20u32.to_be_bytes());
    v.extend(sec);
    v.extend((0..size).map(|i| (i % 13) as u8));
    v
}
