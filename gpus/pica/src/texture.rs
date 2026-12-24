//! PICA200 texture formats: decoding to RGBA8 and encoding from it.
//!
//! Every format is stored in 8x8 tiles, tiles in rows, texels inside a tile
//! in Z (Morton) order: the texel at tile position (x, y) is number
//! [`morton`]`(x, y)`, x in the low bit of each pair (3dbrew
//! "GPU/Internal Registers", `GPUREG_TEXUNITi_ADDRi`, and "CGFX").
//! [`decode`] keeps the memory's row order: row 0 is the first row of the
//! first tile row. The sampler reads that row at t = 1 and the last one
//! at t = 0, so [`decode_sampled`] reverses the rows for a host whose row
//! 0 is t = 0 (Vulkan). That is how devkitPro's tex3ds lays images out: the
//! image's top-left pixel is texel 0 and its subtexture's top is v = 1.0.
//!
//! A cube texture is six such images, one per face, chosen by
//! [`cube_face`].
//!
//! Multi-byte texels are little-endian words; the byte orders below are
//! those of the words in libctru's `GPU_TEXCOLOR` names. ETC1 blocks are
//! little-endian `u64`s (3dbrew "CGFX": the standard format is big-endian),
//! four to a tile in Z order; an ETC1A4 block is a `u64` of 4-bit alphas
//! followed by the colour block. Colour blocks are decoded by the
//! `texture2ddecoder` crate after their bytes are reversed.

/// A texture format, as `GPUREG_TEXUNITi_TYPE` numbers them.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Format {
    Rgba8,
    Rgb8,
    Rgba5551,
    Rgb565,
    Rgba4,
    Ia8,
    Hilo8,
    I8,
    A8,
    Ia4,
    I4,
    A4,
    Etc1,
    Etc1a4,
}

/// Every format, in register order.
pub const FORMATS: [Format; 14] = [
    Format::Rgba8,
    Format::Rgb8,
    Format::Rgba5551,
    Format::Rgb565,
    Format::Rgba4,
    Format::Ia8,
    Format::Hilo8,
    Format::I8,
    Format::A8,
    Format::Ia4,
    Format::I4,
    Format::A4,
    Format::Etc1,
    Format::Etc1a4,
];

/// A texture size or buffer that does not fit the format.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// Width or height zero or not a multiple of 8.
    Size(u32, u32),
    /// The data is shorter than the texture.
    Short { need: usize, have: usize },
    /// ETC1 and ETC1A4 are decoded only: relift has no ETC1 compressor.
    Compressed(Format),
}

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            Error::Size(w, h) => write!(f, "texture size {w}x{h} is not a multiple of 8"),
            Error::Short { need, have } => write!(f, "texture needs {need} bytes, has {have}"),
            Error::Compressed(t) => write!(f, "{t:?} cannot be encoded"),
        }
    }
}

impl std::error::Error for Error {}

impl Format {
    /// The format of register value `v` (bits 0-3 of `GPUREG_TEXUNITi_TYPE`).
    pub fn from_raw(v: u32) -> Option<Format> {
        FORMATS.get(v as usize).copied()
    }

    pub fn raw(self) -> u32 {
        self as u32
    }

    /// Bits a texel takes in memory.
    pub fn bits(self) -> usize {
        match self {
            Format::Rgba8 => 32,
            Format::Rgb8 => 24,
            Format::Rgba5551 | Format::Rgb565 | Format::Rgba4 | Format::Ia8 | Format::Hilo8 => 16,
            Format::I8 | Format::A8 | Format::Ia4 | Format::Etc1a4 => 8,
            Format::I4 | Format::A4 | Format::Etc1 => 4,
        }
    }

    /// The bytes of a `w` x `h` texture.
    pub fn size(self, w: u32, h: u32) -> usize {
        w as usize * h as usize * self.bits() / 8
    }
}

/// The index of texel (x, y) inside an 8x8 tile.
pub fn morton(x: u32, y: u32) -> u32 {
    let mut m = 0;
    for b in 0..3 {
        m |= (x >> b & 1) << (2 * b) | (y >> b & 1) << (2 * b + 1);
    }
    m
}

fn check(t: Format, w: u32, h: u32, len: usize) -> Result<(), Error> {
    if w == 0 || h == 0 || !w.is_multiple_of(8) || !h.is_multiple_of(8) {
        return Err(Error::Size(w, h));
    }
    let need = t.size(w, h);
    if len < need {
        return Err(Error::Short { need, have: len });
    }
    Ok(())
}

/// The position in the image of texel `n` of the tiled order.
fn texel_xy(w: u32, n: u32) -> (u32, u32) {
    let tile = n / 64;
    let i = n % 64;
    let tiles_x = w / 8;
    let mut x = 0;
    let mut y = 0;
    for b in 0..3 {
        x |= (i >> (2 * b) & 1) << b;
        y |= (i >> (2 * b + 1) & 1) << b;
    }
    (tile % tiles_x * 8 + x, tile / tiles_x * 8 + y)
}

fn expand(v: u32, bits: u32) -> u8 {
    match bits {
        1 => (v * 255) as u8,
        4 => (v << 4 | v) as u8,
        5 => (v << 3 | v >> 2) as u8,
        6 => (v << 2 | v >> 4) as u8,
        _ => v as u8,
    }
}

fn texel(t: Format, d: &[u8], n: usize) -> [u8; 4] {
    let half = |k: usize| u32::from(u16::from_le_bytes([d[2 * k], d[2 * k + 1]]));
    let nib = |k: usize| u32::from(d[k / 2] >> (4 * (k & 1)) & 15);
    match t {
        Format::Rgba8 => {
            let b = &d[4 * n..4 * n + 4];
            [b[3], b[2], b[1], b[0]]
        }
        Format::Rgb8 => {
            let b = &d[3 * n..3 * n + 3];
            [b[2], b[1], b[0], 255]
        }
        Format::Rgba5551 => {
            let v = half(n);
            [
                expand(v >> 11 & 31, 5),
                expand(v >> 6 & 31, 5),
                expand(v >> 1 & 31, 5),
                expand(v & 1, 1),
            ]
        }
        Format::Rgb565 => {
            let v = half(n);
            [
                expand(v >> 11 & 31, 5),
                expand(v >> 5 & 63, 6),
                expand(v & 31, 5),
                255,
            ]
        }
        Format::Rgba4 => {
            let v = half(n);
            [
                expand(v >> 12 & 15, 4),
                expand(v >> 8 & 15, 4),
                expand(v >> 4 & 15, 4),
                expand(v & 15, 4),
            ]
        }
        Format::Ia8 => {
            let (a, i) = (d[2 * n], d[2 * n + 1]);
            [i, i, i, a]
        }
        Format::Hilo8 => [d[2 * n + 1], d[2 * n], 0, 255],
        Format::I8 => [d[n], d[n], d[n], 255],
        Format::A8 => [0, 0, 0, d[n]],
        Format::Ia4 => {
            let i = expand(u32::from(d[n] >> 4), 4);
            [i, i, i, expand(u32::from(d[n] & 15), 4)]
        }
        Format::I4 => {
            let i = expand(nib(n), 4);
            [i, i, i, 255]
        }
        Format::A4 => [0, 0, 0, expand(nib(n), 4)],
        Format::Etc1 | Format::Etc1a4 => [0; 4],
    }
}

/// Decodes one ETC1 colour block stored as the PICA200 stores it (a
/// little-endian `u64`): texel (x, y) of the 4x4 block at `out[y * 4 + x]`.
pub fn etc1_block(b: &[u8; 8]) -> [[u8; 4]; 16] {
    let mut be = *b;
    be.reverse();
    let mut px = [0u32; 16];
    texture2ddecoder::decode_etc1_block(&be, &mut px);
    px.map(|p| {
        let [bl, g, r, a] = p.to_le_bytes();
        [r, g, bl, a]
    })
}

/// The alpha of texel (x, y) of an ETC1A4 alpha word: the nibble at
/// `4 * (x * 4 + y)`.
pub fn etc1a4_alpha(word: u64, x: u32, y: u32) -> u8 {
    expand((word >> (4 * (x * 4 + y)) & 15) as u32, 4)
}

fn decode_etc(t: Format, w: u32, h: u32, d: &[u8], out: &mut [u8]) {
    let step = if t == Format::Etc1a4 { 16 } else { 8 };
    let tiles_x = w / 8;
    for tile in 0..(w / 8 * (h / 8)) {
        for k in 0..4u32 {
            let at = (tile * 4 + k) as usize * step;
            let (alpha, color) = if t == Format::Etc1a4 {
                let a: [u8; 8] = d[at..at + 8].try_into().expect("8 bytes");
                (Some(u64::from_le_bytes(a)), at + 8)
            } else {
                (None, at)
            };
            let c: [u8; 8] = d[color..color + 8].try_into().expect("8 bytes");
            let px = etc1_block(&c);
            let bx = tile % tiles_x * 8 + (k & 1) * 4;
            let by = tile / tiles_x * 8 + (k >> 1) * 4;
            for y in 0..4 {
                for x in 0..4 {
                    let mut p = px[(y * 4 + x) as usize];
                    if let Some(a) = alpha {
                        p[3] = etc1a4_alpha(a, x, y);
                    }
                    let o = 4 * ((by + y) * w + bx + x) as usize;
                    out[o..o + 4].copy_from_slice(&p);
                }
            }
        }
    }
}

/// Decodes a `w` x `h` texture of format `t` to RGBA8, rows in memory
/// order.
pub fn decode(t: Format, w: u32, h: u32, d: &[u8]) -> Result<Vec<u8>, Error> {
    check(t, w, h, d.len())?;
    let mut out = vec![0u8; 4 * (w * h) as usize];
    if matches!(t, Format::Etc1 | Format::Etc1a4) {
        decode_etc(t, w, h, d, &mut out);
        return Ok(out);
    }
    for n in 0..w * h {
        let (x, y) = texel_xy(w, n);
        let o = 4 * (y * w + x) as usize;
        out[o..o + 4].copy_from_slice(&texel(t, d, n as usize));
    }
    Ok(out)
}

/// Decodes like [`decode`], rows in sampling order: row 0 is the row the
/// sampler reads at t = 0, the last row in memory.
pub fn decode_sampled(t: Format, w: u32, h: u32, d: &[u8]) -> Result<Vec<u8>, Error> {
    let img = decode(t, w, h, d)?;
    Ok(img
        .chunks_exact(4 * w as usize)
        .rev()
        .flatten()
        .copied()
        .collect())
}

/// The RGBA8 texel a nearest sampler reads at (s, t) from an image whose
/// row 0 is t = 0 (clamped to the edge).
pub fn nearest(img: &[u8], w: u32, h: u32, s: f32, t: f32) -> [u8; 4] {
    let at = |c: f32, n: u32| ((c * n as f32).floor().max(0.0) as u32).min(n - 1);
    let o = 4 * (at(t, h) * w + at(s, w)) as usize;
    img[o..o + 4].try_into().expect("4 bytes")
}

/// A cube face, in `GPUREG_TEXUNIT0_ADDR1..6` order.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Face {
    PosX,
    NegX,
    PosY,
    NegY,
    PosZ,
    NegZ,
}

/// Every face, in register (and Vulkan layer) order.
pub const FACES: [Face; 6] = [
    Face::PosX,
    Face::NegX,
    Face::PosY,
    Face::NegY,
    Face::PosZ,
    Face::NegZ,
];

/// The face and the (s, t) in it that direction `d` (texture coordinate
/// 0's u, v and w) samples: the major axis picks the face (x before y
/// before z on ties), and s and t are `(sc / |ma| + 1) / 2` and
/// `(tc / |ma| + 1) / 2` with sc and tc as Vulkan's and OpenGL's cube
/// map table gives them. The texel at (s, t) is read as in a 2D texture
/// ([`decode_sampled`]'s rows).
pub fn cube_face(d: [f32; 3]) -> (Face, f32, f32) {
    let [x, y, z] = d;
    let (ax, ay, az) = (x.abs(), y.abs(), z.abs());
    let (face, sc, tc, ma) = if ax >= ay && ax >= az {
        if x >= 0.0 {
            (Face::PosX, -z, -y, ax)
        } else {
            (Face::NegX, z, -y, ax)
        }
    } else if ay >= az {
        if y >= 0.0 {
            (Face::PosY, x, z, ay)
        } else {
            (Face::NegY, x, -z, ay)
        }
    } else if z >= 0.0 {
        (Face::PosZ, x, -y, az)
    } else {
        (Face::NegZ, -x, -y, az)
    };
    (face, (sc / ma + 1.0) / 2.0, (tc / ma + 1.0) / 2.0)
}

fn narrow(v: u8, bits: u32) -> u32 {
    u32::from(v) >> (8 - bits)
}

fn intensity(p: [u8; 4]) -> u8 {
    p[0]
}

/// Encodes an RGBA8 image (rows in memory order) as format `t`, keeping
/// the high bits of each channel; intensity formats take the red channel.
/// ETC1 and ETC1A4 are not encoded (see [`tile_etc1`]).
pub fn encode(t: Format, w: u32, h: u32, rgba: &[u8]) -> Result<Vec<u8>, Error> {
    if matches!(t, Format::Etc1 | Format::Etc1a4) {
        return Err(Error::Compressed(t));
    }
    check(Format::Rgba8, w, h, rgba.len())?;
    let mut d = vec![0u8; t.size(w, h)];
    for n in 0..(w * h) as usize {
        let (x, y) = texel_xy(w, n as u32);
        let o = 4 * (y * w + x) as usize;
        let p: [u8; 4] = rgba[o..o + 4].try_into().expect("4 bytes");
        let mut put16 = |v: u32| d[2 * n..2 * n + 2].copy_from_slice(&(v as u16).to_le_bytes());
        match t {
            Format::Rgba8 => d[4 * n..4 * n + 4].copy_from_slice(&[p[3], p[2], p[1], p[0]]),
            Format::Rgb8 => d[3 * n..3 * n + 3].copy_from_slice(&[p[2], p[1], p[0]]),
            Format::Rgba5551 => put16(
                narrow(p[0], 5) << 11
                    | narrow(p[1], 5) << 6
                    | narrow(p[2], 5) << 1
                    | narrow(p[3], 1),
            ),
            Format::Rgb565 => put16(narrow(p[0], 5) << 11 | narrow(p[1], 6) << 5 | narrow(p[2], 5)),
            Format::Rgba4 => put16(
                narrow(p[0], 4) << 12
                    | narrow(p[1], 4) << 8
                    | narrow(p[2], 4) << 4
                    | narrow(p[3], 4),
            ),
            Format::Ia8 => put16(u32::from(intensity(p)) << 8 | u32::from(p[3])),
            Format::Hilo8 => put16(u32::from(p[0]) << 8 | u32::from(p[1])),
            Format::I8 => d[n] = intensity(p),
            Format::A8 => d[n] = p[3],
            Format::Ia4 => d[n] = (narrow(intensity(p), 4) << 4 | narrow(p[3], 4)) as u8,
            Format::I4 | Format::A4 => {
                let v = if t == Format::I4 { intensity(p) } else { p[3] };
                d[n / 2] |= (narrow(v, 4) << (4 * (n & 1))) as u8;
            }
            Format::Etc1 | Format::Etc1a4 => {}
        }
    }
    Ok(d)
}

/// Lays out standard (big-endian) ETC1 blocks, given in rows of 4x4
/// blocks, as a PICA200 ETC1 texture; with `alpha`, one alpha word a block
/// (in the same order) makes it ETC1A4.
pub fn tile_etc1(w: u32, h: u32, blocks: &[[u8; 8]], alpha: Option<&[u64]>) -> Vec<u8> {
    let bw = w / 4;
    let mut d = Vec::new();
    for tile in 0..(w / 8 * (h / 8)) {
        for k in 0..4u32 {
            let bx = tile % (w / 8) * 2 + (k & 1);
            let by = tile / (w / 8) * 2 + (k >> 1);
            let i = (by * bw + bx) as usize;
            if let Some(a) = alpha {
                d.extend_from_slice(&a[i].to_le_bytes());
            }
            let mut b = blocks[i];
            b.reverse();
            d.extend_from_slice(&b);
        }
    }
    d
}
