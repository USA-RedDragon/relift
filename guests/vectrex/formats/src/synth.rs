//! Synthetic images for tests and tools; never game data.

use crate::header::{END, MAGIC};

/// A header: copyright `g GCE <year>`, the music pointer and the title
/// lines (height, width, y, x, text).
pub fn header(year: &str, music: u16, lines: &[(i8, u8, i8, i8, &str)]) -> Vec<u8> {
    let mut v = MAGIC.to_vec();
    v.push(b' ');
    v.extend(year.as_bytes());
    v.push(END);
    v.extend(music.to_be_bytes());
    for &(h, w, y, x, t) in lines {
        v.extend([h as u8, w, y as u8, x as u8]);
        v.extend(t.as_bytes());
        v.push(END);
    }
    v.push(0);
    v
}

/// A cartridge of `len` bytes: a header with one title line, then a
/// branch-to-self loop (`BRA *`), then filler.
pub fn cart(len: usize, title: &str) -> Vec<u8> {
    let mut v = header("2026", 0xFD0D, &[(-8, 0x50, 0x20, -0x40, title)]);
    v.extend([0x20, 0xFE]);
    v.extend((v.len()..len).map(|i| (i % 251) as u8));
    v.truncate(len);
    v
}

/// A 64 KiB image of two banks, each with its own title.
pub fn banked(title0: &str, title1: &str) -> Vec<u8> {
    let mut v = cart(0x8000, title0);
    v.extend(cart(0x8000, title1));
    v
}

/// An 8 KiB system ROM shape: filler with the given RESET vector and the
/// other vectors pointing at 0xE000. Not a real ROM.
pub fn system_rom(reset: u16) -> Vec<u8> {
    let mut v: Vec<u8> = (0..0x2000).map(|i| (i % 253) as u8).collect();
    for i in 0..6 {
        v[0x1FF2 + 2 * i..0x1FF4 + 2 * i].copy_from_slice(&0xE000u16.to_be_bytes());
    }
    v[0x1FFE..].copy_from_slice(&reset.to_be_bytes());
    v
}
