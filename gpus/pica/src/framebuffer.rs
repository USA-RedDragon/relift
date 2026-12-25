//! The colour and depth buffer formats of `GPUREG_COLORBUFFER_FORMAT` and
//! `GPUREG_DEPTHBUFFER_FORMAT`, their pixel encodings, and the
//! framebuffer's 8x8 tiling.
//!
//! Colour components are stored "in reverse byte order, with the most
//! significant bits used first" (3dbrew): a pixel is a little-endian word
//! with red in its high bits. Pixels are addressed like textures: 8x8 tiles
//! in rows, Z order inside a tile ([`crate::texture::morton`]); (x, y) of
//! [`offset`] are memory coordinates (row 0 is the first tile row in
//! memory). The first row in memory is the top of the window (window y =
//! height - 1, y up) and the last is window row 0, as in textures, so the
//! tile and untile functions, which take and give window rows (row 0
//! first, the host image's order), reverse them. The 32x32
//! block mode (`GPUREG_FRAMEBUFFER_BLOCK32`) is refused: its layout is not
//! documented. Rules marked assumed are in README.md ("Output merger").

use crate::texture::morton;

/// A colour buffer format.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ColorFormat {
    Rgba8,
    Rgb8,
    Rgba5551,
    Rgb565,
    Rgba4,
}

impl ColorFormat {
    /// From `GPUREG_COLORBUFFER_FORMAT` bits 16-18 (libctru `GPU_COLORBUF`).
    pub fn from_raw(v: u32) -> Option<ColorFormat> {
        Some(match v {
            0 => ColorFormat::Rgba8,
            1 => ColorFormat::Rgb8,
            2 => ColorFormat::Rgba5551,
            3 => ColorFormat::Rgb565,
            4 => ColorFormat::Rgba4,
            _ => return None,
        })
    }

    pub fn bytes(self) -> usize {
        match self {
            ColorFormat::Rgba8 => 4,
            ColorFormat::Rgb8 => 3,
            _ => 2,
        }
    }

    /// Bits of red, green, blue and alpha.
    pub fn bits(self) -> [u32; 4] {
        match self {
            ColorFormat::Rgba8 => [8, 8, 8, 8],
            ColorFormat::Rgb8 => [8, 8, 8, 0],
            ColorFormat::Rgba5551 => [5, 5, 5, 1],
            ColorFormat::Rgb565 => [5, 6, 5, 0],
            ColorFormat::Rgba4 => [4, 4, 4, 4],
        }
    }

    pub fn has_alpha(self) -> bool {
        self.bits()[3] != 0
    }
}

/// A depth buffer format.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum DepthFormat {
    D16,
    D24,
    D24S8,
}

impl DepthFormat {
    /// From `GPUREG_DEPTHBUFFER_FORMAT` bits 0-1.
    pub fn from_raw(v: u32) -> Option<DepthFormat> {
        Some(match v {
            0 => DepthFormat::D16,
            2 => DepthFormat::D24,
            3 => DepthFormat::D24S8,
            _ => return None,
        })
    }

    pub fn bytes(self) -> usize {
        match self {
            DepthFormat::D16 => 2,
            DepthFormat::D24 => 3,
            DepthFormat::D24S8 => 4,
        }
    }

    pub fn depth_bits(self) -> u32 {
        match self {
            DepthFormat::D16 => 16,
            _ => 24,
        }
    }

    pub fn has_stencil(self) -> bool {
        self == DepthFormat::D24S8
    }

    /// The largest depth value.
    pub fn max(self) -> u32 {
        (1 << self.depth_bits()) - 1
    }

    /// A depth in 0..1 as a stored value: `round(z max)` clamped (assumed).
    pub fn quantize(self, z: f32) -> u32 {
        let m = self.max();
        let v = (f64::from(z.clamp(0.0, 1.0)) * f64::from(m) + 0.5).floor();
        (v as u32).min(m)
    }
}

/// An 8-bit channel to `n` bits (truncation, assumed).
pub fn narrow(v: u8, n: u32) -> u32 {
    if n == 0 { 0 } else { u32::from(v) >> (8 - n) }
}

/// `n` bits to 8 by bit replication (as the texture formats).
pub fn widen(v: u32, n: u32) -> u8 {
    match n {
        0 => 255,
        8 => v as u8,
        1 => (v & 1) as u8 * 255,
        _ => {
            let mut r = 0u32;
            let mut s = 8i32;
            while s > 0 {
                s -= n as i32;
                r |= if s >= 0 { v << s } else { v >> -s };
            }
            (r & 255) as u8
        }
    }
}

/// The packed value of an RGBA colour, red in the high bits.
pub fn pack(f: ColorFormat, c: [u8; 4]) -> u32 {
    let b = f.bits();
    let mut v = 0;
    for k in 0..4 {
        v = v << b[k] | narrow(c[k], b[k]);
    }
    v
}

pub fn unpack(f: ColorFormat, v: u32) -> [u8; 4] {
    let b = f.bits();
    let mut out = [255u8; 4];
    let mut shift = 0;
    for k in (0..4).rev() {
        let m = (1u32 << b[k]) - 1;
        if b[k] != 0 {
            out[k] = widen(v >> shift & m, b[k]);
        }
        shift += b[k];
    }
    out
}

/// A colour pixel's bytes (little-endian, [`ColorFormat::bytes`] long).
pub fn encode_color(f: ColorFormat, c: [u8; 4]) -> Vec<u8> {
    pack(f, c).to_le_bytes()[..f.bytes()].to_vec()
}

pub fn decode_color(f: ColorFormat, b: &[u8]) -> [u8; 4] {
    let mut w = [0u8; 4];
    w[..f.bytes()].copy_from_slice(&b[..f.bytes()]);
    unpack(f, u32::from_le_bytes(w))
}

/// A depth pixel's bytes: the depth in the low 16 or 24 bits, stencil in
/// bits 24-31 for D24S8.
pub fn encode_depth(f: DepthFormat, depth: u32, stencil: u8) -> Vec<u8> {
    let w = depth & f.max()
        | if f.has_stencil() {
            u32::from(stencil) << 24
        } else {
            0
        };
    w.to_le_bytes()[..f.bytes()].to_vec()
}

/// (depth, stencil; 0 without a stencil buffer).
pub fn decode_depth(f: DepthFormat, b: &[u8]) -> (u32, u8) {
    let mut w = [0u8; 4];
    w[..f.bytes()].copy_from_slice(&b[..f.bytes()]);
    let w = u32::from_le_bytes(w);
    (
        w & f.max(),
        if f.has_stencil() { (w >> 24) as u8 } else { 0 },
    )
}

/// The byte offset of pixel (x, y) of a buffer `width` pixels wide (a
/// multiple of 8) with `bytes` per pixel, in 8x8 tiles; `None` in 32x32
/// block mode.
pub fn offset(x: u32, y: u32, width: u32, bytes: usize, block32: bool) -> Option<usize> {
    if block32 {
        return None;
    }
    let tile = (y / 8) * (width / 8) + x / 8;
    Some((tile as usize * 64 + morton(x % 8, y % 8) as usize) * bytes)
}

/// The byte offset of window pixel (x, y), y up from the bottom row.
pub fn window_offset(x: u32, y: u32, width: u32, height: u32, bytes: usize) -> usize {
    offset(x, height - 1 - y, width, bytes, false).unwrap_or(0)
}

/// Lays out `w` × `h` RGBA window rows (row 0, the bottom, first) in `f`.
pub fn tile_color(f: ColorFormat, w: u32, h: u32, rgba: &[u8]) -> Vec<u8> {
    let n = f.bytes();
    let mut out = vec![0u8; (w * h) as usize * n];
    for y in 0..h {
        for x in 0..w {
            let i = 4 * (y * w + x) as usize;
            let o = window_offset(x, y, w, h, n);
            let px: [u8; 4] = rgba[i..i + 4].try_into().unwrap_or([0; 4]);
            out[o..o + n].copy_from_slice(&encode_color(f, px));
        }
    }
    out
}

/// The RGBA window rows (row 0, the bottom, first) of a tiled colour
/// buffer.
pub fn untile_color(f: ColorFormat, w: u32, h: u32, d: &[u8]) -> Vec<u8> {
    let n = f.bytes();
    let mut out = vec![0u8; 4 * (w * h) as usize];
    for y in 0..h {
        for x in 0..w {
            let o = window_offset(x, y, w, h, n);
            let i = 4 * (y * w + x) as usize;
            out[i..i + 4].copy_from_slice(&decode_color(f, &d[o..o + n]));
        }
    }
    out
}

/// Lays out (depth, stencil) window rows (row 0 first) in `f`.
pub fn tile_depth(f: DepthFormat, w: u32, h: u32, px: &[(u32, u8)]) -> Vec<u8> {
    let n = f.bytes();
    let mut out = vec![0u8; (w * h) as usize * n];
    for y in 0..h {
        for x in 0..w {
            let (z, s) = px[(y * w + x) as usize];
            let o = window_offset(x, y, w, h, n);
            out[o..o + n].copy_from_slice(&encode_depth(f, z, s));
        }
    }
    out
}

/// The (depth, stencil) window rows (row 0 first) of a tiled depth buffer.
pub fn untile_depth(f: DepthFormat, w: u32, h: u32, d: &[u8]) -> Vec<(u32, u8)> {
    let n = f.bytes();
    (0..w * h)
        .map(|i| {
            let o = window_offset(i % w, i / w, w, h, n);
            decode_depth(f, &d[o..o + n])
        })
        .collect()
}
