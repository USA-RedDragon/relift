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
//!
//! A host keeps a buffer in the Vulkan format of [`ColorFormat::host_formats`]
//! or [`DepthFormat::host_formats`] its device can render to: the packed
//! 16-bit formats hold the same channels at the same widths, so a pixel
//! moves between guest memory and the host image unchanged
//! ([`untile_host`], [`tile_host`], [`untile_depth_host`],
//! [`tile_depth_host`]); a fallback wider than the guest's format is
//! quantized when it is written back.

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

    /// The Vulkan formats a host renders this format in, best first: the
    /// packed format with the same channel widths, then its other channel
    /// orders, then [`vk::R8G8B8A8`] (always renderable; RGB8 has no
    /// common three-byte render format and is RGBA8 with alpha writes
    /// masked).
    pub fn host_formats(self) -> &'static [u32] {
        match self {
            ColorFormat::Rgba8 | ColorFormat::Rgb8 => &[vk::R8G8B8A8],
            ColorFormat::Rgb565 => &[vk::R5G6B5, vk::B5G6R5, vk::R8G8B8A8],
            ColorFormat::Rgba5551 => &[vk::R5G5B5A1, vk::B5G5R5A1, vk::A1R5G5B5, vk::R8G8B8A8],
            ColorFormat::Rgba4 => &[vk::R4G4B4A4, vk::B4G4R4A4, vk::R8G8B8A8],
        }
    }
}

/// The `VkFormat` numbers of the host formats.
pub mod vk {
    pub const R4G4B4A4: u32 = 2;
    pub const B4G4R4A4: u32 = 3;
    pub const R5G6B5: u32 = 4;
    pub const B5G6R5: u32 = 5;
    pub const R5G5B5A1: u32 = 6;
    pub const B5G5R5A1: u32 = 7;
    pub const A1R5G5B5: u32 = 8;
    pub const R8G8B8A8: u32 = 37;
    pub const D16: u32 = 124;
    pub const X8_D24: u32 = 125;
    pub const D32: u32 = 126;
    pub const D24S8: u32 = 129;
    pub const D32S8: u32 = 130;
}

/// A host colour format's pixel: bytes, and per channel (R, G, B, A) the
/// width and the shift in the little-endian word (width 0: absent).
pub fn host_layout(format: u32) -> Option<(usize, [u32; 4], [u32; 4])> {
    Some(match format {
        vk::R4G4B4A4 => (2, [4; 4], [12, 8, 4, 0]),
        vk::B4G4R4A4 => (2, [4; 4], [4, 8, 12, 0]),
        vk::R5G6B5 => (2, [5, 6, 5, 0], [11, 5, 0, 0]),
        vk::B5G6R5 => (2, [5, 6, 5, 0], [0, 5, 11, 0]),
        vk::R5G5B5A1 => (2, [5, 5, 5, 1], [11, 6, 1, 0]),
        vk::B5G5R5A1 => (2, [5, 5, 5, 1], [1, 6, 11, 0]),
        vk::A1R5G5B5 => (2, [5, 5, 5, 1], [10, 5, 0, 15]),
        vk::R8G8B8A8 => (4, [8; 4], [0, 8, 16, 24]),
        _ => return None,
    })
}

/// Bytes a pixel of a host format takes in a buffer copy: the colour, or
/// the depth aspect of a depth format (its stencil aspect is one byte).
pub fn host_bytes(format: u32) -> usize {
    match format {
        vk::D16 => 2,
        vk::X8_D24 | vk::D32 | vk::D24S8 | vk::D32S8 => 4,
        f => host_layout(f).map_or(0, |l| l.0),
    }
}

/// Whether a host depth format has a stencil aspect.
pub fn host_has_stencil(format: u32) -> bool {
    matches!(format, vk::D24S8 | vk::D32S8)
}

/// Bits of depth a host depth format keeps as an integer (0 for float).
fn host_depth_bits(format: u32) -> Option<u32> {
    match format {
        vk::D16 => Some(16),
        vk::X8_D24 | vk::D24S8 => Some(24),
        vk::D32 | vk::D32S8 => Some(0),
        _ => None,
    }
}

/// A channel of `from` bits as `to` bits: unchanged at equal widths, else
/// through 8 bits ([`widen`], then [`narrow`]); absent channels read 255.
fn convert(v: u32, from: u32, to: u32) -> u32 {
    if from == to {
        v
    } else if to == 0 {
        0
    } else {
        let e = if from == 0 { 255 } else { widen(v, from) };
        narrow(e, to)
    }
}

fn host_pixel(f: ColorFormat, l: (usize, [u32; 4], [u32; 4]), b: &[u8]) -> Vec<u8> {
    let (n, hw, hs) = l;
    let fb = f.bits();
    let mut w = [0u8; 4];
    w[..f.bytes()].copy_from_slice(&b[..f.bytes()]);
    let v = u32::from_le_bytes(w);
    let mut shift = 0;
    let mut out = 0u32;
    for k in (0..4).rev() {
        let c = v >> shift & ((1u32 << fb[k]) - 1);
        shift += fb[k];
        out |= convert(c, fb[k], hw[k]) << hs[k];
    }
    out.to_le_bytes()[..n].to_vec()
}

fn guest_pixel(f: ColorFormat, l: (usize, [u32; 4], [u32; 4]), b: &[u8]) -> Vec<u8> {
    let (n, hw, hs) = l;
    let fb = f.bits();
    let mut w = [0u8; 4];
    w[..n].copy_from_slice(&b[..n]);
    let v = u32::from_le_bytes(w);
    let mut out = 0u32;
    for k in 0..4 {
        let c = v >> hs[k] & ((1u32 << hw[k]) - 1);
        out = out << fb[k] | convert(c, hw[k], fb[k]);
    }
    out.to_le_bytes()[..f.bytes()].to_vec()
}

/// A tiled colour buffer as window rows (row 0 first) of host format
/// `format`; `None` for a format this does not know.
pub fn untile_host(
    f: ColorFormat,
    format: u32,
    w: u32,
    h: u32,
    block32: bool,
    d: &[u8],
) -> Option<Vec<u8>> {
    let l = host_layout(format)?;
    let n = f.bytes();
    let mut out = Vec::with_capacity((w * h) as usize * l.0);
    for y in 0..h {
        for x in 0..w {
            let o = offset(x, h - 1 - y, w, n, block32)?;
            out.extend(host_pixel(f, l, &d[o..o + n]));
        }
    }
    Some(out)
}

/// The reverse of [`untile_host`].
pub fn tile_host(
    f: ColorFormat,
    format: u32,
    w: u32,
    h: u32,
    block32: bool,
    host: &[u8],
) -> Option<Vec<u8>> {
    let l = host_layout(format)?;
    let n = f.bytes();
    let mut out = vec![0u8; (w * h) as usize * n];
    for y in 0..h {
        for x in 0..w {
            let i = l.0 * (y * w + x) as usize;
            let o = offset(x, h - 1 - y, w, n, block32)?;
            out[o..o + n].copy_from_slice(&guest_pixel(f, l, &host[i..i + l.0]));
        }
    }
    Some(out)
}

/// A tiled depth buffer as the depth aspect of host format `format`
/// (window rows, row 0 first) and one stencil byte a pixel. Equal widths
/// keep the value; a wider integer format scales it (`round(v (2^m - 1) /
/// (2^n - 1))`); a float format holds `v / (2^n - 1)`.
pub fn untile_depth_host(
    f: DepthFormat,
    format: u32,
    w: u32,
    h: u32,
    block32: bool,
    d: &[u8],
) -> Option<(Vec<u8>, Vec<u8>)> {
    let bits = host_depth_bits(format)?;
    let n = f.bytes();
    let px: Vec<_> = (0..w * h)
        .map(|i| {
            let o = offset(i % w, h - 1 - i / w, w, n, block32)?;
            Some(decode_depth(f, &d[o..o + n]))
        })
        .collect::<Option<_>>()?;
    let max = f64::from(f.max());
    let mut depth = Vec::with_capacity(px.len() * host_bytes(format));
    for &(z, _) in &px {
        let v = match bits {
            0 => ((f64::from(z) / max) as f32).to_bits(),
            b if b == f.depth_bits() => z,
            b => (f64::from(z) * f64::from((1u32 << b) - 1) / max + 0.5).floor() as u32,
        };
        depth.extend(&v.to_le_bytes()[..host_bytes(format)]);
    }
    Some((depth, px.iter().map(|p| p.1).collect()))
}

/// The reverse of [`untile_depth_host`]; a float depth is quantized
/// ([`DepthFormat::quantize`]).
pub fn tile_depth_host(
    f: DepthFormat,
    format: u32,
    w: u32,
    h: u32,
    block32: bool,
    depth: &[u8],
    stencil: &[u8],
) -> Option<Vec<u8>> {
    let bits = host_depth_bits(format)?;
    let n = host_bytes(format);
    let px: Vec<(u32, u8)> = (0..(w * h) as usize)
        .map(|k| {
            let mut b = [0u8; 4];
            b[..n].copy_from_slice(&depth[n * k..n * k + n]);
            let v = u32::from_le_bytes(b);
            let z = match bits {
                0 => f.quantize(f32::from_bits(v)),
                b => {
                    let m = (1u32 << b) - 1;
                    if b == f.depth_bits() {
                        v & m
                    } else {
                        f.quantize((f64::from(v & m) / f64::from(m)) as f32)
                    }
                }
            };
            (z, stencil.get(k).copied().unwrap_or(0))
        })
        .collect();
    let n = f.bytes();
    let mut out = vec![0; px.len() * n];
    for (i, &(z, st)) in (0..w * h).zip(&px) {
        let o = offset(i % w, h - 1 - i / w, w, n, block32)?;
        out[o..o + n].copy_from_slice(&encode_depth(f, z, st));
    }
    Some(out)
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

    /// The Vulkan depth formats a host keeps this format in, best first:
    /// the one of the same width, then wider ones. A device supports D16,
    /// at least one of X8_D24 and D32, and at least one of D24S8 and
    /// D32S8 as attachments (Vulkan's required format support).
    pub fn host_formats(self) -> &'static [u32] {
        match self {
            DepthFormat::D16 => &[vk::D16, vk::X8_D24, vk::D32],
            DepthFormat::D24 => &[vk::X8_D24, vk::D32, vk::D24S8, vk::D32S8],
            DepthFormat::D24S8 => &[vk::D24S8, vk::D32S8],
        }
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

pub fn offset(x: u32, y: u32, width: u32, bytes: usize, block32: bool) -> Option<usize> {
    if block32 && (!width.is_multiple_of(32) || x >= width) {
        return None;
    }
    let tile = if block32 {
        let block = (y as usize / 32) * (width as usize / 32) + x as usize / 32;
        block * 16 + morton(x / 8 % 4, y / 8 % 4) as usize
    } else {
        ((y / 8) * (width / 8) + x / 8) as usize
    };
    Some((tile * 64 + morton(x % 8, y % 8) as usize) * bytes)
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
