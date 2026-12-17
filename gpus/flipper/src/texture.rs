//! Texture maps: the BP texture registers of a map (mode, image size and
//! format, address) and its image in main memory decoded to RGBA8.
//!
//! Formats and tile layouts from YAGCD and libogc's `gx.h` (zlib), facts
//! only. Images are stored in tiles, left to right then top to bottom; the
//! texels in a tile row-major:
//! - I4 (0) 8x8 tiles, 4 bits a texel, the high nibble first.
//! - I8 (1) and IA4 (2) 8x4 tiles, a byte a texel (IA4: alpha in the high
//!   nibble).
//! - IA8 (3), RGB565 (4), RGB5A3 (5) 4x4 tiles, 16 bits a texel, big
//!   endian (IA8: the alpha byte first).
//! - RGBA8 (6) 4x4 tiles of 64 bytes: 16 AR pairs, then 16 GB pairs.
//! - CMPR (14) 8x8 tiles of four 4x4 DXT1 blocks (top left, top right,
//!   bottom left, bottom right): two RGB565 colours big endian, then a byte
//!   a row with texel 0 in bits 7-6.
//!
//! - C4 (8), C8 (9), C14X2 (10): the tile layouts of I4, I8 and IA8 with\n//!   palette indices (C14X2 takes the low 14 bits); the palette's 16-bit\n//!   entries (TLUT format 0 IA8, 1 RGB565, 2 RGB5A3) come from the TLUT\n//!   memory (BP 0x64/0x65 loads it, TX_SETTLUT 0x98 + n picks the offset).
//!
//! CMPR's in-between colours weigh the two ends 5/8 and 3/8 (Dolphin's
//! observed behaviour, the oracle; its code is not used).

use alloc::vec;
use alloc::vec::Vec;

use core::hash::{Hash, Hasher};

/// Texture formats (BP 0x88 bits 20-23).
pub const TF_I4: u32 = 0;
/// 8-bit intensity.
pub const TF_I8: u32 = 1;
/// 4-bit intensity, 4-bit alpha.
pub const TF_IA4: u32 = 2;
/// 8-bit intensity, 8-bit alpha.
pub const TF_IA8: u32 = 3;
/// RGB565.
pub const TF_RGB565: u32 = 4;
/// RGB555, or RGB444 with 3-bit alpha.
pub const TF_RGB5A3: u32 = 5;
/// RGBA8 in two planes per tile.
pub const TF_RGBA8: u32 = 6;
/// 4-bit palette index.
pub const TF_C4: u32 = 8;
/// 8-bit palette index.
pub const TF_C8: u32 = 9;
/// 14-bit palette index in 16 bits.
pub const TF_C14X2: u32 = 10;
/// DXT1-like compression.
pub const TF_CMPR: u32 = 14;

/// A texture map's registers, decoded.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct TexMap {
    /// Width and height in texels.
    pub width: u32,
    /// Height in texels.
    pub height: u32,
    /// The format (`TF_*`).
    pub format: u32,
    /// The image's physical address.
    pub addr: u32,
    /// Wrap per axis: 0 clamp, 1 repeat, 2 mirror.
    pub wrap_s: u8,
    /// Wrap in t.
    pub wrap_t: u8,
    /// Linear magnification.
    pub mag_linear: bool,
    /// Linear minification (any of the linear base filters).
    pub min_linear: bool,
    /// The mipmap filter (TX_MODE0 bits 5-6): 0 none, 1 nearest, 2 linear.
    pub mip_filter: u8,
    /// The palette's byte offset in TLUT memory (TX_SETTLUT bits 0-9, << 9).
    pub tlut_addr: u32,
    /// The palette's entry format (TX_SETTLUT bits 10-11).
    pub tlut_format: u8,
}

/// The BP register offset of map `n`'s registers: maps 0 to 3 at
/// 0x80 + n (mode 0), 0x88 + n (image 0), 0x94 + n (image 3); maps 4 to 7
/// the same 0x20 higher.
fn bank(n: usize) -> usize {
    if n < 4 { n } else { 0x20 + n - 4 }
}

impl TexMap {
    /// Map `n`'s registers from the BP file `bp`.
    pub fn of(bp: &[u32; 256], n: usize) -> TexMap {
        let b = bank(n & 7);
        let mode = bp[0x80 + b];
        let img = bp[0x88 + b];
        TexMap {
            width: (img & 0x3FF) + 1,
            height: (img >> 10 & 0x3FF) + 1,
            format: img >> 20 & 0xF,
            addr: (bp[0x94 + b] & 0xFF_FFFF) << 5,
            wrap_s: (mode & 3).min(2) as u8,
            wrap_t: (mode >> 2 & 3).min(2) as u8,
            mag_linear: mode >> 4 & 1 != 0,
            min_linear: mode >> 7 & 1 != 0,
            mip_filter: (mode >> 5 & 3) as u8,
            tlut_addr: (bp[0x98 + b] & 0x3FF) << 9,
            tlut_format: (bp[0x98 + b] >> 10 & 3) as u8,
        }
    }

    /// IMAGE1 selects a preloaded texture. IMAGE1 and IMAGE2 point to
    /// 32-byte lines, not main-memory addresses.
    pub(crate) fn manual_lines(bp: &[u32; 256], n: usize) -> Option<[usize; 2]> {
        let b = bank(n & 7);
        (bp[0x8c + b] & (1 << 21) != 0)
            .then(|| [bp[0x8c + b], bp[0x90 + b]].map(|reg| (reg & 0x7fff) as usize))
    }

    /// Reassemble the layout consumed by the ordinary tiled decoder. Mips
    /// alternate banks, except RGBA8 which takes both planes for every tile.
    pub(crate) fn resident_chain(&self, st: &crate::State, mut lines: [usize; 2]) -> Vec<u8> {
        let mut bytes = Vec::new();
        for level in 0..self.levels() {
            let size = self
                .level(level)
                .size()
                .expect("a supported texture format");
            for i in 0..size / 32 {
                let plane = if self.format == TF_RGBA8 {
                    i & 1
                } else {
                    level & 1
                };
                bytes.extend_from_slice(st.tmem_line(lines[plane]));
                lines[plane] += 1;
            }
        }
        bytes
    }

    /// The tile size in texels and bytes, None for a format not decoded.
    fn tile(&self) -> Option<(u32, u32, usize)> {
        Some(match self.format {
            TF_I4 | TF_C4 | TF_CMPR => (8, 8, 32),
            TF_I8 | TF_IA4 | TF_C8 => (8, 4, 32),
            TF_IA8 | TF_RGB565 | TF_RGB5A3 | TF_C14X2 => (4, 4, 32),
            TF_RGBA8 => (4, 4, 64),
            _ => return None,
        })
    }

    /// The bytes the image takes in memory (whole tiles), None for a
    /// format not decoded.
    pub fn size(&self) -> Option<usize> {
        let (tw, th, tb) = self.tile()?;
        Some(self.width.div_ceil(tw) as usize * self.height.div_ceil(th) as usize * tb)
    }

    /// Mip levels the image has in memory: one without a mipmap filter,
    /// else down to 1x1 (the larger side's log2 plus one).
    pub fn levels(&self) -> usize {
        if self.mip_filter == 0 {
            1
        } else {
            (32 - self.width.max(self.height).leading_zeros()) as usize
        }
    }

    /// Level `l` as a map of its own (sides halved, at least 1).
    fn level(&self, l: usize) -> TexMap {
        TexMap {
            width: (self.width >> l).max(1),
            height: (self.height >> l).max(1),
            ..*self
        }
    }

    /// The bytes all levels take in memory, back to back, None for a
    /// format not decoded.
    pub fn chain_size(&self) -> Option<usize> {
        (0..self.levels()).try_fold(0, |a, l| Some(a + self.level(l).size()?))
    }

    /// Every level decoded to RGBA8, level 0 first (`bytes` from
    /// [`TexMap::addr`], [`TexMap::chain_size`] long; `pal` the TLUT
    /// memory from [`TexMap::tlut_addr`]).
    pub fn decode_chain(&self, bytes: &[u8], pal: &[u8]) -> Option<Vec<u8>> {
        let mut out = Vec::new();
        let mut at = 0;
        for l in 0..self.levels() {
            let m = self.level(l);
            let n = m.size()?;
            out.extend(m.decode(&bytes[at.min(bytes.len())..(at + n).min(bytes.len())], pal)?);
            at += n;
        }
        Some(out)
    }

    /// The id of the decoded contents: a hash of the registers that shape
    /// the image and of its bytes.
    pub fn id(&self, bytes: &[u8]) -> u64 {
        let mut h = siphasher::sip::SipHasher13::new();
        (self.width, self.height, self.format, self.addr).hash(&mut h);
        (self.mip_filter, self.tlut_format).hash(&mut h);
        bytes.hash(&mut h);
        h.finish()
    }

    /// The image in `bytes` (from [`TexMap::addr`], [`TexMap::size`] long)
    /// as `width * height` RGBA8 texels, row-major, top row first; None
    /// for a format not decoded.
    pub fn decode(&self, bytes: &[u8], pal: &[u8]) -> Option<Vec<u8>> {
        let (tw, th, tb) = self.tile()?;
        let (w, h) = (self.width as usize, self.height as usize);
        let mut out = vec![0u8; w * h * 4];
        if self.format == TF_RGB565
            && w != 0
            && h != 0
            && w.is_multiple_of(4)
            && h.is_multiple_of(4)
            && let Some(rgba_len) = w.checked_mul(h).and_then(|n| n.checked_mul(4))
            && let Some(full) = bytes.get(..rgba_len / 2)
        {
            decode_rgb565_tiles(full, &mut out, w);
            return Some(out);
        }
        let tiles_x = self.width.div_ceil(tw) as usize;
        let (tw, th) = (tw as usize, th as usize);
        let mut put = |x: usize, y: usize, px: [u8; 4]| {
            if x < w && y < h {
                out[(y * w + x) * 4..][..4].copy_from_slice(&px);
            }
        };
        for (t, tile) in bytes.chunks(tb).enumerate() {
            if tile.len() < tb {
                break;
            }
            let (x0, y0) = (t % tiles_x * tw, t / tiles_x * th);
            if y0 >= h {
                break;
            }
            match self.format {
                TF_CMPR => {
                    for (s, sub) in tile.as_chunks::<8>().0.iter().enumerate() {
                        let pal = cmpr_palette(sub);
                        for r in 0..4 {
                            for c in 0..4 {
                                let i = sub[4 + r] >> (6 - 2 * c) & 3;
                                put(x0 + s % 2 * 4 + c, y0 + s / 2 * 4 + r, pal[i as usize]);
                            }
                        }
                    }
                }
                TF_RGBA8 => {
                    for k in 0..16 {
                        let (a, r) = (tile[2 * k], tile[2 * k + 1]);
                        let (g, b) = (tile[32 + 2 * k], tile[32 + 2 * k + 1]);
                        put(x0 + k % 4, y0 + k / 4, [r, g, b, a]);
                    }
                }
                _ => {
                    for k in 0..tw * th {
                        put(
                            x0 + k % tw,
                            y0 + k / tw,
                            texel(self.format, tile, k, pal, self.tlut_format),
                        );
                    }
                }
            }
        }
        Some(out)
    }
}

/// Decode complete 4x4 tiles directly into consecutive groups of four row texels.
/// The generic decoder still handles cropped edges and incomplete tile data.
fn decode_rgb565_tiles(bytes: &[u8], out: &mut [u8], width: usize) {
    let stride = width * 4;
    for (band, rows) in bytes
        .chunks_exact(width * 8)
        .zip(out.chunks_exact_mut(stride * 4))
    {
        let tiles = band.as_chunks::<32>().0;
        for (r, row) in rows.chunks_exact_mut(stride).enumerate() {
            for (tile, pixels) in tiles.iter().zip(row.as_chunks_mut::<16>().0) {
                let words = tile.as_chunks::<8>().0[r].as_chunks::<2>().0;
                for (word, pixel) in words.iter().zip(pixels.as_chunks_mut::<4>().0) {
                    let v = u32::from(u16::from_be_bytes(*word));
                    let (r, g, b) = (v >> 11, v >> 5 & 63, v & 31);
                    let rgba = 0xff00_0000
                        | (r << 3)
                        | (r >> 2)
                        | (g << 10)
                        | ((g >> 4) << 8)
                        | (b << 19)
                        | ((b >> 2) << 16);
                    *pixel = rgba.to_le_bytes();
                }
            }
        }
    }
}

/// `x` of `bits` bits widened to 8 by repeating its high bits.
fn widen(x: u32, bits: u32) -> u8 {
    let mut v = 0;
    let mut at = 8 - bits as i32;
    while at > -(bits as i32) {
        v |= if at >= 0 { x << at } else { x >> -at };
        at -= bits as i32;
    }
    v as u8
}

fn rgb565(v: u32) -> [u8; 4] {
    [
        widen(v >> 11, 5),
        widen(v >> 5 & 63, 6),
        widen(v & 31, 5),
        255,
    ]
}

/// Texel `k` of a tile in a format of 4, 8 or 16 bits a texel.
fn texel(format: u32, tile: &[u8], k: usize, pal: &[u8], tfmt: u8) -> [u8; 4] {
    let half = |k: usize| u32::from(u16::from_be_bytes([tile[2 * k], tile[2 * k + 1]]));
    let entry = |i: usize| -> [u8; 4] {
        let Some(b) = pal.get(2 * i..2 * i + 2) else {
            return [0; 4];
        };
        let v = u32::from(u16::from_be_bytes([b[0], b[1]]));
        match tfmt {
            0 => [b[1], b[1], b[1], b[0]],
            1 => rgb565(v),
            _ => rgb5a3(v),
        }
    };
    match format {
        TF_C4 => entry(usize::from(tile[k / 2] >> (4 * (1 - k % 2)) & 15)),
        TF_C8 => entry(usize::from(tile[k])),
        TF_C14X2 => entry((half(k) & 0x3FFF) as usize),
        TF_I4 => {
            let i = widen(u32::from(tile[k / 2] >> (4 * (1 - k % 2)) & 15), 4);
            [i, i, i, i]
        }
        TF_I8 => [tile[k]; 4],
        TF_IA4 => {
            let (a, i) = (
                widen(u32::from(tile[k] >> 4), 4),
                widen(u32::from(tile[k] & 15), 4),
            );
            [i, i, i, a]
        }
        TF_IA8 => {
            let (a, i) = (tile[2 * k], tile[2 * k + 1]);
            [i, i, i, a]
        }
        TF_RGB565 => rgb565(half(k)),
        _ => rgb5a3(half(k)),
    }
}

fn rgb5a3(v: u32) -> [u8; 4] {
    if v & 0x8000 != 0 {
        [
            widen(v >> 10 & 31, 5),
            widen(v >> 5 & 31, 5),
            widen(v & 31, 5),
            255,
        ]
    } else {
        [
            widen(v >> 8 & 15, 4),
            widen(v >> 4 & 15, 4),
            widen(v & 15, 4),
            widen(v >> 12 & 7, 3),
        ]
    }
}

/// The four colours of a CMPR block.
fn cmpr_palette(b: &[u8]) -> [[u8; 4]; 4] {
    let c0 = u32::from(u16::from_be_bytes([b[0], b[1]]));
    let c1 = u32::from(u16::from_be_bytes([b[2], b[3]]));
    let (p0, p1) = (rgb565(c0), rgb565(c1));
    let mix = |a: [u8; 4], b: [u8; 4]| -> [u8; 4] {
        let m = |x: u8, y: u8| ((u32::from(x) * 5 + u32::from(y) * 3) >> 3) as u8;
        [m(a[0], b[0]), m(a[1], b[1]), m(a[2], b[2]), 255]
    };
    if c0 > c1 {
        [p0, p1, mix(p0, p1), mix(p1, p0)]
    } else {
        // The half colour is the floor of the average of the 8-bit colours:
        // (c0 + c1) / 2 per channel, as the software renderer the sweep is
        // checked against decodes it (Dolphin 2609 TextureDecoder_Common.cpp
        // :605 and :610, TexDecoder_DecodeTexel). Dolphin master's
        // std::midpoint (eb956a158c, a refactor) rounds toward c0 instead and
        // differs when c0's channel is the larger by an odd amount.
        let h = |x: u8, y: u8| ((u32::from(x) + u32::from(y)) / 2) as u8;
        let m = [h(p0[0], p1[0]), h(p0[1], p1[1]), h(p0[2], p1[2])];
        [p0, p1, [m[0], m[1], m[2], 255], [m[0], m[1], m[2], 0]]
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn map(format: u32, w: u32, h: u32) -> TexMap {
        TexMap {
            width: w,
            height: h,
            format,
            addr: 0,
            wrap_s: 0,
            wrap_t: 0,
            mag_linear: false,
            min_linear: false,
            mip_filter: 0,
            tlut_addr: 0,
            tlut_format: 0,
        }
    }

    fn px(img: &[u8], w: usize, x: usize, y: usize) -> [u8; 4] {
        img[(y * w + x) * 4..][..4].try_into().unwrap()
    }

    #[test]
    fn lesson8s_map_registers_decode() {
        let mut bp = [0u32; 256];
        bp[0x80] = 0x95;
        bp[0x88] = 0x41FC7F;
        bp[0x94] = 0xE86;
        let m = TexMap::of(&bp, 0);
        assert_eq!(
            m,
            TexMap {
                width: 128,
                height: 128,
                format: TF_RGB565,
                addr: 0xE86 << 5,
                wrap_s: 1,
                wrap_t: 1,
                mag_linear: true,
                min_linear: true,
                mip_filter: 0,
                tlut_addr: 0,
                tlut_format: 0,
            }
        );
        assert_eq!(m.size(), Some(128 * 128 * 2));
        bp[0xA9] = 0x41FC7F;
        assert_eq!(TexMap::of(&bp, 5).width, 128, "maps 4-7 0x20 higher");
    }

    #[test]
    fn rgb565_tiles_are_4x4_in_row_order() {
        // 8x4: two tiles. Texel k of tile t holds colour t*16 + k as blue.
        let m = map(TF_RGB565, 8, 4);
        let bytes: Vec<u8> = (0..32u16).flat_map(|v| (v & 31).to_be_bytes()).collect();
        let img = m.decode(&bytes, &[]).unwrap();
        assert_eq!(px(&img, 8, 0, 0), [0, 0, 0, 255]);
        assert_eq!(
            px(&img, 8, 3, 1),
            [0, 0, widen(7, 5), 255],
            "tile 0, texel 7"
        );
        assert_eq!(
            px(&img, 8, 4, 0),
            [0, 0, widen(16, 5), 255],
            "tile 1, texel 0"
        );
        assert_eq!(rgb565(0xFFFF), [255; 4]);
        assert_eq!(rgb565(0xF800), [255, 0, 0, 255]);
    }

    #[test]
    fn rgb565_expands_every_word_in_screen_order() {
        let m = map(TF_RGB565, 256, 256);
        let bytes: Vec<u8> = (0..=u16::MAX).flat_map(u16::to_be_bytes).collect();
        let rgba = m.decode(&bytes, &[]).unwrap();
        for y in 0..256 {
            for x in 0..256 {
                let tile = (y / 4 * 64 + x / 4) * 16;
                let word = tile + y % 4 * 4 + x % 4;
                let (r, g, b) = (word >> 11, (word >> 5) & 63, word & 31);
                assert_eq!(
                    px(&rgba, 256, x, y),
                    [
                        (r * 8 + r / 4) as u8,
                        (g * 4 + g / 16) as u8,
                        (b * 8 + b / 4) as u8,
                        255
                    ],
                    "({x}, {y}), RGB565 word {word:#06x}"
                );
            }
        }
    }

    #[test]
    fn rgb5a3_has_two_modes() {
        let m = map(TF_RGB5A3, 4, 4);
        let mut b = vec![0u8; 32];
        b[0..2].copy_from_slice(&0xFC00u16.to_be_bytes());
        b[2..4].copy_from_slice(&0x3F00u16.to_be_bytes());
        let img = m.decode(&b, &[]).unwrap();
        assert_eq!(px(&img, 4, 0, 0), [255, 0, 0, 255], "RGB555 opaque");
        assert_eq!(
            px(&img, 4, 1, 0),
            [255, 0, 0, widen(3, 3)],
            "RGB444 with 3-bit alpha"
        );
    }

    #[test]
    fn rgba8_tiles_split_ar_and_gb() {
        let m = map(TF_RGBA8, 4, 4);
        let mut b = vec![0u8; 64];
        b[2] = 10; // texel 1 alpha
        b[3] = 20; // red
        b[34] = 30; // green
        b[35] = 40; // blue
        let img = m.decode(&b, &[]).unwrap();
        assert_eq!(px(&img, 4, 1, 0), [20, 30, 40, 10]);
        assert_eq!(m.size(), Some(64));
    }

    #[test]
    fn intensity_formats() {
        let i4 = map(TF_I4, 8, 8).decode(&[0xF0; 32], &[]).unwrap();
        assert_eq!((px(&i4, 8, 0, 0), px(&i4, 8, 1, 0)), ([255; 4], [0; 4]));
        let mut b = vec![0u8; 32];
        b[9] = 0x80;
        let i8 = map(TF_I8, 8, 4).decode(&b, &[]).unwrap();
        assert_eq!(px(&i8, 8, 1, 1), [0x80; 4], "texel 9 is row 1, column 1");
        let ia4 = map(TF_IA4, 8, 4).decode(&[0xF0; 32], &[]).unwrap();
        assert_eq!(
            px(&ia4, 8, 0, 0),
            [0, 0, 0, 255],
            "alpha in the high nibble"
        );
        let mut b = vec![0u8; 32];
        b[0] = 0x40;
        b[1] = 0xC0;
        let ia8 = map(TF_IA8, 4, 4).decode(&b, &[]).unwrap();
        assert_eq!(
            px(&ia8, 4, 0, 0),
            [0xC0, 0xC0, 0xC0, 0x40],
            "alpha byte first"
        );
    }

    #[test]
    fn cmpr_blocks_and_both_modes() {
        let m = map(TF_CMPR, 8, 8);
        let mut b = vec![0u8; 32];
        // Block 0: c0 white > c1 black; row 0 indices 0 1 2 3.
        b[0..4].copy_from_slice(&[0xFF, 0xFF, 0, 0]);
        b[4] = 0b00_01_10_11;
        // Block 1 (top right): c0 black <= c1 white: index 3 transparent.
        b[8..12].copy_from_slice(&[0, 0, 0xFF, 0xFF]);
        b[12] = 0b10_11_00_00;
        // Block 2 (bottom left): row 1 all index 1.
        b[16..20].copy_from_slice(&[0xF8, 0, 0, 0x1F]);
        b[21] = 0x55;
        let img = m.decode(&b, &[]).unwrap();
        assert_eq!(px(&img, 8, 0, 0), [255; 4]);
        assert_eq!(px(&img, 8, 1, 0), [0, 0, 0, 255]);
        assert_eq!(px(&img, 8, 2, 0), [159, 159, 159, 255], "5/8 white");
        assert_eq!(px(&img, 8, 3, 0), [95, 95, 95, 255], "3/8 white");
        assert_eq!(px(&img, 8, 4, 0), [127, 127, 127, 255], "the half");
        assert_eq!(
            px(&img, 8, 5, 0),
            [127, 127, 127, 0],
            "the half colour, transparent"
        );
        assert_eq!(px(&img, 8, 2, 5), [0, 0, 255, 255], "block 2's c1 is blue");
        assert_eq!(m.size(), Some(32));
    }

    #[test]
    fn an_odd_size_reads_whole_tiles_and_crops() {
        let m = map(TF_RGB565, 5, 3);
        assert_eq!(m.size(), Some(2 * 32));
        let mut b = vec![0u8; 64];
        b[32..34].copy_from_slice(&0xF800u16.to_be_bytes());
        let img = m.decode(&b, &[]).unwrap();
        assert_eq!(img.len(), 5 * 3 * 4);
        assert_eq!(px(&img, 5, 4, 0), [255, 0, 0, 255], "tile 1's first texel");
        assert_eq!(
            map(7, 4, 4).decode(&b, &[]),
            None,
            "format 7 is not decoded"
        );
    }

    #[test]
    fn the_id_follows_the_bytes() {
        let m = map(TF_I8, 8, 4);
        assert_eq!(m.id(&[1; 32]), m.id(&[1; 32]));
        assert_ne!(m.id(&[1; 32]), m.id(&[2; 32]));
        assert_ne!(m.id(&[1; 32]), TexMap { addr: 32, ..m }.id(&[1; 32]));
    }

    #[test]
    fn palette_formats_read_the_tlut() {
        // IA8, RGB565 and RGB5A3 entries; index 1 of a C4 tile.
        let mut pal = vec![0u8; 64];
        pal[2..4].copy_from_slice(&[0x40, 0xC0]);
        let mut m = map(TF_C4, 8, 8);
        let mut b = vec![0u8; 32];
        b[0] = 0x01;
        assert_eq!(
            px(&m.decode(&b, &pal).unwrap(), 8, 1, 0),
            [0xC0, 0xC0, 0xC0, 0x40],
            "IA8"
        );
        pal[2..4].copy_from_slice(&0xF800u16.to_be_bytes());
        m.tlut_format = 1;
        assert_eq!(
            px(&m.decode(&b, &pal).unwrap(), 8, 1, 0),
            [255, 0, 0, 255],
            "RGB565"
        );
        pal[2..4].copy_from_slice(&0xFC00u16.to_be_bytes());
        m.tlut_format = 2;
        assert_eq!(
            px(&m.decode(&b, &pal).unwrap(), 8, 1, 0),
            [255, 0, 0, 255],
            "RGB5A3"
        );
        // C8: a byte a texel; C14X2: 14 bits of a 16-bit texel.
        let mut c8 = map(TF_C8, 8, 4);
        c8.tlut_format = 2;
        let mut b8 = vec![0u8; 32];
        b8[0] = 1;
        assert_eq!(
            px(&c8.decode(&b8, &pal).unwrap(), 8, 0, 0),
            [255, 0, 0, 255]
        );
        let mut c14 = map(TF_C14X2, 4, 4);
        c14.tlut_format = 2;
        let mut b14 = vec![0u8; 32];
        b14[0..2].copy_from_slice(&0xC001u16.to_be_bytes());
        assert_eq!(
            px(&c14.decode(&b14, &pal).unwrap(), 4, 0, 0),
            [255, 0, 0, 255],
            "the top two bits are ignored"
        );
    }

    #[test]
    fn a_mip_chain_halves_to_one_texel() {
        let mut m = map(TF_RGB565, 16, 8);
        assert_eq!((m.levels(), m.chain_size()), (1, Some(16 * 8 * 2)));
        m.mip_filter = 2;
        assert_eq!(m.levels(), 5, "16, 8, 4, 2, 1");
        // 16x8 = 256 B, 8x4 = 64 B, 4x2 and below take one 4x4 tile each (32 B).
        assert_eq!(m.chain_size(), Some(256 + 64 + 32 * 3));
        let img = m.decode_chain(&vec![0u8; 256 + 64 + 96], &[]).unwrap();
        assert_eq!(img.len(), (128 + 32 + 8 + 2 + 1) * 4);
    }

    #[test]
    fn cmpr_two_colour_mode_half_colour_is_the_floor_of_the_average() {
        let mut b = vec![0u8; 32];
        // c0 = RGB565 0x0004 (blue 4 -> 33) <= c1 = 0x0020 (green 1 -> 4):
        // the two-colour mode.
        b[0..2].copy_from_slice(&0x0004u16.to_be_bytes());
        b[2..4].copy_from_slice(&0x0020u16.to_be_bytes());
        b[4] = 0b00_01_10_11;
        let img = map(TF_CMPR, 8, 8).decode(&b, &[]).unwrap();
        assert_eq!(px(&img, 8, 0, 0), [0, 0, 33, 255]);
        assert_eq!(px(&img, 8, 1, 0), [0, 4, 0, 255]);
        // Blue (33 + 0) / 2 = 16, not 17 (rounding toward c0).
        assert_eq!(
            px(&img, 8, 2, 0),
            [0, 2, 16, 255],
            "the half colour is opaque"
        );
        assert_eq!(
            px(&img, 8, 3, 0),
            [0, 2, 16, 0],
            "index 3 is the half colour, transparent"
        );
    }
}
