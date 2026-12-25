//! Multi-bitmap files (`.mbm`) of EKA1: a direct file store holding
//! bitmaps, each an `SEpocBitmapHeader` and its pixel data, as bmconv and
//! ngage-toolchain's `png2mbm.py` write them. ROM-image bitmap files are
//! recognised by UID1 and refused with a named error.
//!
//! The store opens with UID1 `0x10000037`, UID2 `0x10000042`, UID3 0 and
//! their checked-UID word, then the offset of the trailer: a bitmap count
//! and one file offset per bitmap. Pixel rows are padded to 32 bits (24-bit
//! rows to 12 bytes), low pixels first within a byte.

use crate::{rd_u32, uid_checksum};
use std::fmt;

/// UID1 of a direct file store, the container of a multi-bitmap file.
pub const UID_STORE: u32 = 0x1000_0037;
/// UID2 of a multi-bitmap file.
pub const UID_MBM: u32 = 0x1000_0042;
/// UID1 of a ROM-image multi-bitmap file, refused by name.
pub const UID_ROM_MBM: u32 = 0x1000_0041;
/// The size of an `SEpocBitmapHeader`.
pub const HEADER_SIZE: usize = 40;

/// The display mode of a bitmap, from its bits per pixel and colour flag.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DisplayMode {
    Gray2,
    Gray4,
    Gray16,
    Gray256,
    Color16,
    Color256,
    Color4K,
    Color64K,
    Color16M,
}

impl DisplayMode {
    /// The mode of a header's bits per pixel and colour flag; `None` for a
    /// combination EKA1 does not have.
    pub fn of(bpp: u32, color: u32) -> Option<DisplayMode> {
        match (bpp, color != 0) {
            (1, false) => Some(DisplayMode::Gray2),
            (2, false) => Some(DisplayMode::Gray4),
            (4, false) => Some(DisplayMode::Gray16),
            (8, false) => Some(DisplayMode::Gray256),
            (4, true) => Some(DisplayMode::Color16),
            (8, true) => Some(DisplayMode::Color256),
            (12, true) => Some(DisplayMode::Color4K),
            (16, true) => Some(DisplayMode::Color64K),
            (24, true) => Some(DisplayMode::Color16M),
            _ => None,
        }
    }

    /// The bits per pixel of the mode.
    pub fn bpp(self) -> u32 {
        match self {
            DisplayMode::Gray2 => 1,
            DisplayMode::Gray4 => 2,
            DisplayMode::Gray16 | DisplayMode::Color16 => 4,
            DisplayMode::Gray256 | DisplayMode::Color256 => 8,
            DisplayMode::Color4K => 12,
            DisplayMode::Color64K => 16,
            DisplayMode::Color16M => 24,
        }
    }
}

/// The compression of a bitmap's pixel data.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Compression {
    None,
    ByteRle,
    TwelveBitRle,
    SixteenBitRle,
    TwentyFourBitRle,
}

impl Compression {
    /// The compression of a header's raw value; `None` for any other value.
    pub fn from_raw(v: u32) -> Option<Compression> {
        match v {
            0 => Some(Compression::None),
            1 => Some(Compression::ByteRle),
            2 => Some(Compression::TwelveBitRle),
            3 => Some(Compression::SixteenBitRle),
            4 => Some(Compression::TwentyFourBitRle),
            _ => None,
        }
    }
}

/// An `SEpocBitmapHeader`, field for field.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BitmapHeader {
    /// The header and the pixel data, in bytes.
    pub bitmap_size: u32,
    pub struct_size: u32,
    pub width: u32,
    pub height: u32,
    pub twips_width: u32,
    pub twips_height: u32,
    pub bpp: u32,
    pub color: u32,
    pub palette_entries: u32,
    pub compression: u32,
}

/// One bitmap of a store.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bitmap<'a> {
    /// Its position in the store, from 0.
    pub index: usize,
    /// The file offset of its header.
    pub offset: u32,
    pub header: BitmapHeader,
    pub mode: DisplayMode,
    pub compression: Compression,
    /// The pixel data after the header, still compressed.
    pub data: &'a [u8],
}

/// A multi-bitmap file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mbm<'a> {
    pub uids: [u32; 3],
    pub uid_check: u32,
    /// The file offset of the trailer.
    pub trailer: u32,
    pub bitmaps: Vec<Bitmap<'a>>,
}

/// Why a multi-bitmap file or one of its bitmaps was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum MbmError {
    /// Shorter than the 20-byte store header.
    TooShort {
        len: usize,
    },
    /// A ROM-image bitmap file (UID1 `0x10000041`).
    RomImage,
    /// UIDs that are not a multi-bitmap store's.
    NotMbm {
        uids: [u32; 3],
    },
    UidChecksum {
        stored: u32,
        computed: u32,
    },
    /// The trailer or its offset table runs past the end of the file.
    Trailer {
        offset: u32,
        len: usize,
    },
    /// A bitmap header or its data runs past the end of the file.
    BitmapOutOfBounds {
        index: usize,
        offset: u32,
    },
    /// A header size other than 40.
    StructSize {
        index: usize,
        size: u32,
    },
    /// A bitmap size smaller than its header.
    BitmapSize {
        index: usize,
        size: u32,
    },
    /// A zero or negative width or height.
    Dimensions {
        index: usize,
        width: u32,
        height: u32,
    },
    /// A bits-per-pixel and colour pair EKA1 does not have.
    UnsupportedMode {
        index: usize,
        bpp: u32,
        color: u32,
    },
    /// A palette, which Symbian bitmaps never carry.
    Palette {
        index: usize,
        entries: u32,
    },
    UnknownCompression {
        index: usize,
        raw: u32,
    },
    /// A compression that does not belong to the bitmap's bits per pixel.
    CompressionMode {
        index: usize,
        compression: Compression,
        bpp: u32,
    },
    /// Decoded pixels would exceed the reader's limit.
    TooLarge {
        index: usize,
    },
    /// Compressed data that ends inside a run or before the last row.
    Rle {
        index: usize,
        decoded: usize,
        need: usize,
    },
    /// Uncompressed data shorter than its rows.
    PixelData {
        index: usize,
        need: usize,
        have: usize,
    },
}

impl fmt::Display for MbmError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            MbmError::TooShort { len } => write!(f, "{len} bytes is too short for a store header"),
            MbmError::RomImage => write!(f, "a ROM-image bitmap file, not read"),
            MbmError::NotMbm { uids } => write!(
                f,
                "UIDs {:#010x} {:#010x} {:#010x} are not a multi-bitmap file's",
                uids[0], uids[1], uids[2]
            ),
            MbmError::UidChecksum { stored, computed } => {
                write!(f, "UID checksum {stored:#010x}, computed {computed:#010x}")
            }
            MbmError::Trailer { offset, len } => write!(
                f,
                "trailer at {offset:#x} runs past the end of the {len}-byte file"
            ),
            MbmError::BitmapOutOfBounds { index, offset } => {
                write!(
                    f,
                    "bitmap {index} at {offset:#x} runs past the end of the file"
                )
            }
            MbmError::StructSize { index, size } => {
                write!(f, "bitmap {index}: header size {size}, not 40")
            }
            MbmError::BitmapSize { index, size } => {
                write!(f, "bitmap {index}: size {size} is smaller than its header")
            }
            MbmError::Dimensions {
                index,
                width,
                height,
            } => write!(f, "bitmap {index}: size {width}x{height} is not positive"),
            MbmError::UnsupportedMode { index, bpp, color } => write!(
                f,
                "bitmap {index}: {bpp} bits per pixel with colour {color} is not an EKA1 mode"
            ),
            MbmError::Palette { index, entries } => {
                write!(f, "bitmap {index}: {entries} palette entries")
            }
            MbmError::UnknownCompression { index, raw } => {
                write!(f, "bitmap {index}: unknown compression {raw}")
            }
            MbmError::CompressionMode {
                index,
                compression,
                bpp,
            } => write!(
                f,
                "bitmap {index}: {compression:?} does not apply to {bpp} bits per pixel"
            ),
            MbmError::Rle {
                index,
                decoded,
                need,
            } => write!(
                f,
                "bitmap {index}: compressed data ends after {decoded} of {need} bytes"
            ),
            MbmError::TooLarge { index } => write!(f, "bitmap {index}: too large to decode"),
            MbmError::PixelData { index, need, have } => write!(
                f,
                "bitmap {index}: {have} bytes of pixel data, {need} needed"
            ),
        }
    }
}

impl std::error::Error for MbmError {}

/// The bytes of one pixel row of a bitmap `width` pixels wide: rows are
/// padded to 32 bits, 12-bit pixels take 16 bits, and 24-bit rows are
/// padded to 12 bytes.
pub fn scanline_bytes(width: u32, mode: DisplayMode) -> u64 {
    let w = u64::from(width);
    match mode {
        DisplayMode::Color16M => (w * 3).div_ceil(12) * 12,
        DisplayMode::Color4K => w.div_ceil(2) * 4,
        m => (w * u64::from(m.bpp())).div_ceil(32) * 4,
    }
}

impl BitmapHeader {
    fn read(b: &[u8], at: usize) -> Option<BitmapHeader> {
        let f = |i: usize| rd_u32(b, at + i * 4);
        Some(BitmapHeader {
            bitmap_size: f(0)?,
            struct_size: f(1)?,
            width: f(2)?,
            height: f(3)?,
            twips_width: f(4)?,
            twips_height: f(5)?,
            bpp: f(6)?,
            color: f(7)?,
            palette_entries: f(8)?,
            compression: f(9)?,
        })
    }
}

impl<'a> Mbm<'a> {
    /// Reads a multi-bitmap file and every bitmap header in it.
    ///
    /// # Errors
    ///
    /// The first malformed field, as a [`MbmError`].
    ///
    /// coverage: symbian/mbm store.uids store.checksum store.trailer store.rom
    pub fn parse(bytes: &'a [u8]) -> Result<Mbm<'a>, MbmError> {
        let len = bytes.len();
        if len < 20 {
            return Err(MbmError::TooShort { len });
        }
        let rd = |at| rd_u32(bytes, at).ok_or(MbmError::TooShort { len });
        let uids = [rd(0)?, rd(4)?, rd(8)?];
        if uids[0] == UID_ROM_MBM {
            return Err(MbmError::RomImage);
        }
        if uids != [UID_STORE, UID_MBM, 0] {
            return Err(MbmError::NotMbm { uids });
        }
        let uid_check = rd(12)?;
        let computed = uid_checksum(uids[0], uids[1], uids[2]);
        if uid_check != computed {
            return Err(MbmError::UidChecksum {
                stored: uid_check,
                computed,
            });
        }
        let trailer = rd(16)?;
        let bad_trailer = MbmError::Trailer {
            offset: trailer,
            len,
        };
        let count = rd_u32(bytes, trailer as usize).ok_or(bad_trailer.clone())? as usize;
        let table = (trailer as usize)
            .checked_add(4)
            .filter(|&t| (len - t) / 4 >= count)
            .ok_or(bad_trailer)?;
        let mut bitmaps = Vec::with_capacity(count);
        for index in 0..count {
            let offset = rd_u32(bytes, table + index * 4).unwrap_or(u32::MAX);
            bitmaps.push(read_bitmap(bytes, index, offset)?);
        }
        Ok(Mbm {
            uids,
            uid_check,
            trailer,
            bitmaps,
        })
    }
}

/// coverage: symbian/mbm header.fields header.checks
fn read_bitmap(bytes: &[u8], index: usize, offset: u32) -> Result<Bitmap<'_>, MbmError> {
    let oob = MbmError::BitmapOutOfBounds { index, offset };
    let at = offset as usize;
    let header = BitmapHeader::read(bytes, at).ok_or(oob.clone())?;
    if header.struct_size as usize != HEADER_SIZE {
        return Err(MbmError::StructSize {
            index,
            size: header.struct_size,
        });
    }
    if (header.bitmap_size as usize) < HEADER_SIZE {
        return Err(MbmError::BitmapSize {
            index,
            size: header.bitmap_size,
        });
    }
    let data = at
        .checked_add(header.bitmap_size as usize)
        .and_then(|end| bytes.get(at + HEADER_SIZE..end))
        .ok_or(oob)?;
    let mode = DisplayMode::of(header.bpp, header.color).ok_or(MbmError::UnsupportedMode {
        index,
        bpp: header.bpp,
        color: header.color,
    })?;
    let compression =
        Compression::from_raw(header.compression).ok_or(MbmError::UnknownCompression {
            index,
            raw: header.compression,
        })?;
    if header.width == 0
        || header.height == 0
        || header.width > i32::MAX as u32
        || header.height > i32::MAX as u32
    {
        return Err(MbmError::Dimensions {
            index,
            width: header.width,
            height: header.height,
        });
    }
    if header.palette_entries != 0 {
        return Err(MbmError::Palette {
            index,
            entries: header.palette_entries,
        });
    }
    let native = match mode.bpp() {
        12 => Compression::TwelveBitRle,
        16 => Compression::SixteenBitRle,
        24 => Compression::TwentyFourBitRle,
        _ => Compression::ByteRle,
    };
    if compression != Compression::None && compression != native {
        return Err(MbmError::CompressionMode {
            index,
            compression,
            bpp: header.bpp,
        });
    }
    Ok(Bitmap {
        index,
        offset,
        header,
        mode,
        compression,
        data,
    })
}

impl Bitmap<'_> {
    /// The bytes of one pixel row.
    pub fn stride(&self) -> usize {
        scanline_bytes(self.header.width, self.mode) as usize
    }

    /// The uncompressed pixel rows, `stride` bytes each.
    ///
    /// # Errors
    ///
    /// Data shorter than the rows, as [`MbmError::PixelData`].
    ///
    /// coverage: symbian/mbm compression.0
    pub fn pixels(&self) -> Result<Vec<u8>, MbmError> {
        let index = self.index;
        let need = self.pixel_bytes()?;
        let have = self.data.len();
        match self.compression {
            Compression::None => match self.data.get(..need) {
                Some(rows) => Ok(rows.to_vec()),
                None => Err(MbmError::PixelData { index, need, have }),
            },
            Compression::TwelveBitRle => unpack_twelve(self.data, need, index),
            Compression::ByteRle => unpack(self.data, need, 1, index),
            Compression::SixteenBitRle => unpack(self.data, need, 2, index),
            Compression::TwentyFourBitRle => unpack(self.data, need, 3, index),
        }
    }

    fn pixel_bytes(&self) -> Result<usize, MbmError> {
        let index = self.index;
        let rows = scanline_bytes(self.header.width, self.mode)
            .checked_mul(u64::from(self.header.height))
            .filter(|&n| n <= MAX_PIXEL_BYTES)
            .ok_or(MbmError::TooLarge { index })?;
        Ok(rows as usize)
    }

    /// The pixels as RGBA8888, rows top down, alpha 255, with the standard
    /// palettes for the 4- and 8-bit colour modes.
    ///
    /// # Errors
    ///
    /// The malformed pixel data, as a [`MbmError`].
    pub fn rgba(&self) -> Result<Vec<u8>, MbmError> {
        let raw = self.pixels()?;
        let stride = self.stride();
        let w = self.header.width as usize;
        let h = self.header.height as usize;
        let mut out = Vec::with_capacity(w * h * 4);
        for row in raw.chunks_exact(stride).take(h) {
            for x in 0..w {
                let [r, g, b] = pixel(row, x, self.mode);
                out.extend_from_slice(&[r, g, b, 255]);
            }
        }
        Ok(out)
    }
}

const MAX_PIXEL_BYTES: u64 = 1 << 28;

/// Undoes byte, 16-bit or 24-bit RLE with `unit`-byte pixels: a signed
/// count byte, then for a count `n >= 0` one pixel repeated `n + 1` times,
/// for a negative count `-n` pixels copied. A run past the end of the rows
/// is cut there.
///
/// coverage: symbian/mbm compression.1 compression.3 compression.4
fn unpack(src: &[u8], need: usize, unit: usize, index: usize) -> Result<Vec<u8>, MbmError> {
    let mut out = Vec::with_capacity(need);
    let mut at = 0;
    let short = |decoded| MbmError::Rle {
        index,
        decoded,
        need,
    };
    while out.len() < need {
        let count = *src.get(at).ok_or(short(out.len()))? as i8;
        at += 1;
        if count >= 0 {
            let px = src.get(at..at + unit).ok_or(short(out.len()))?;
            at += unit;
            for _ in 0..=count {
                out.extend_from_slice(px);
            }
        } else {
            let n = usize::from(count.unsigned_abs()) * unit;
            let run = src.get(at..at + n).ok_or(short(out.len()))?;
            at += n;
            out.extend_from_slice(run);
        }
    }
    out.truncate(need);
    Ok(out)
}

/// Undoes 12-bit RLE: little-endian 16-bit words, each a pixel in the low
/// 12 bits repeated one more time than the top 4 bits say.
///
/// coverage: symbian/mbm compression.2
fn unpack_twelve(src: &[u8], need: usize, index: usize) -> Result<Vec<u8>, MbmError> {
    let mut out = Vec::with_capacity(need);
    let mut words = src.as_chunks::<2>().0.iter();
    while out.len() < need {
        let w = u16::from_le_bytes(*words.next().ok_or(MbmError::Rle {
            index,
            decoded: out.len(),
            need,
        })?);
        let px = (w & 0x0FFF).to_le_bytes();
        for _ in 0..=(w >> 12) {
            out.extend_from_slice(&px);
        }
    }
    out.truncate(need);
    Ok(out)
}

fn sub_byte(row: &[u8], x: usize, bpp: usize) -> u8 {
    let bit = x * bpp;
    (row[bit / 8] >> (bit % 8)) & ((1u8 << bpp) - 1)
}

fn le16(row: &[u8], x: usize) -> u16 {
    u16::from_le_bytes([row[x * 2], row[x * 2 + 1]])
}

/// coverage: symbian/mbm mode.gray2 mode.gray4 mode.gray16 mode.gray256 mode.color16 mode.color256 mode.color4k mode.color64k mode.color16m row.stride
fn pixel(row: &[u8], x: usize, mode: DisplayMode) -> [u8; 3] {
    let grey = |v: u8| [v, v, v];
    match mode {
        DisplayMode::Gray2 => grey(sub_byte(row, x, 1) * 0xFF),
        DisplayMode::Gray4 => grey(sub_byte(row, x, 2) * 0x55),
        DisplayMode::Gray16 => grey(sub_byte(row, x, 4) * 0x11),
        DisplayMode::Gray256 => grey(row[x]),
        DisplayMode::Color16 => color16(sub_byte(row, x, 4)),
        DisplayMode::Color256 => color256(row[x]),
        DisplayMode::Color4K => {
            let v = le16(row, x);
            let n = |s: u16| ((v >> s) & 0xF) as u8 * 0x11;
            [n(8), n(4), n(0)]
        }
        DisplayMode::Color64K => {
            let v = le16(row, x);
            let r = ((v & 0xF800) >> 8) as u8;
            let g = ((v & 0x07E0) >> 3) as u8;
            let b = ((v & 0x001F) << 3) as u8;
            [r | (r >> 5), g | (g >> 6), b | (b >> 5)]
        }
        DisplayMode::Color16M => [row[x * 3 + 2], row[x * 3 + 1], row[x * 3]],
    }
}

/// Entry `i` of the standard 16-colour palette (`EColor16`), as red,
/// green, blue. The `TRgb` reference names the set: black, white, and dark
/// and light grey, red, green, blue, cyan, magenta and yellow. The dark
/// colours use 0x80 per channel, the light ones 0xFF, and the greys 0x55
/// and 0xAA, in index order black, dark grey, dark red, dark yellow, dark
/// green, red, yellow, green, magenta, blue, cyan, dark magenta, dark blue,
/// dark cyan, grey, white.
///
/// coverage: symbian/mbm palette.color16
pub fn color16(i: u8) -> [u8; 3] {
    const D: u8 = 0x80;
    const L: u8 = 0xFF;
    const COLOR16: [[u8; 3]; 16] = [
        [0, 0, 0],
        [0x55, 0x55, 0x55],
        [D, 0, 0],
        [D, D, 0],
        [0, D, 0],
        [L, 0, 0],
        [L, L, 0],
        [0, L, 0],
        [L, 0, L],
        [0, 0, L],
        [0, L, L],
        [D, 0, D],
        [0, 0, D],
        [0, D, D],
        [0xAA, 0xAA, 0xAA],
        [L, L, L],
    ];
    COLOR16[usize::from(i & 0xF)]
}

/// Entry `i` of the standard 256-colour palette (`EColor256`), as red,
/// green, blue, computed rather than tabled. The composition is the one
/// the Symbian `TRgb` reference documents: the 216 colours of a 6x6x6
/// cube of multiples of 51 (0x33), plus the 10 remaining shades of pure
/// red, green, blue and grey, which are the multiples of 0x11 that are not
/// multiples of 0x33. The index layout puts the cube (red fastest, then
/// green, then blue) at 0 to 107 and 148 to 255, and the 40 shades between
/// them: the five darker grey, red, green and blue shades, then the five
/// lighter blue, green, red and grey shades.
///
/// coverage: symbian/mbm palette.color256
pub fn color256(i: u8) -> [u8; 3] {
    let cube = |c: u8| [(c % 6) * 0x33, ((c / 6) % 6) * 0x33, (c / 36) * 0x33];
    let shade = |n: u8| (n + n / 2 + 1) * 0x11;
    match i {
        0..=107 => cube(i),
        148..=255 => cube(i - 40),
        _ => {
            let k = i - 108;
            let ramp = if k < 20 { k } else { k - 20 };
            let v = shade(ramp % 5 + if k < 20 { 0 } else { 5 });
            match (k < 20, ramp / 5) {
                (true, 0) | (false, 3) => [v, v, v],
                (true, 1) | (false, 2) => [v, 0, 0],
                (_, 1) | (true, 2) => [0, v, 0],
                _ => [0, 0, v],
            }
        }
    }
}

/// A writer of synthetic multi-bitmap files for tests and fixtures, in the
/// layout of ngage-toolchain's `png2mbm.py`: the 20-byte store header, each
/// bitmap's header and uncompressed rows, then the trailer. Twips are two
/// per pixel.
#[derive(Clone, Debug, Default)]
pub struct MbmBuilder {
    bitmaps: Vec<Vec<u8>>,
}

impl MbmBuilder {
    pub fn new() -> MbmBuilder {
        MbmBuilder::default()
    }

    /// Adds a bitmap of `rows`, already padded to the mode's stride.
    pub fn push(&mut self, width: u32, height: u32, mode: DisplayMode, rows: Vec<u8>) {
        let color = u32::from(!matches!(
            mode,
            DisplayMode::Gray2 | DisplayMode::Gray4 | DisplayMode::Gray16 | DisplayMode::Gray256
        ));
        let mut b = Vec::with_capacity(HEADER_SIZE + rows.len());
        for v in [
            (HEADER_SIZE + rows.len()) as u32,
            HEADER_SIZE as u32,
            width,
            height,
            width.wrapping_mul(2),
            height.wrapping_mul(2),
            mode.bpp(),
            color,
            0,
            0,
        ] {
            b.extend_from_slice(&v.to_le_bytes());
        }
        b.extend_from_slice(&rows);
        self.bitmaps.push(b);
    }

    /// The file.
    pub fn build(&self) -> Vec<u8> {
        let body: usize = self.bitmaps.iter().map(Vec::len).sum();
        let trailer = (20 + body) as u32;
        let mut out = Vec::with_capacity(20 + body + 4 + 4 * self.bitmaps.len());
        for v in [
            UID_STORE,
            UID_MBM,
            0,
            uid_checksum(UID_STORE, UID_MBM, 0),
            trailer,
        ] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        let mut offsets = Vec::with_capacity(self.bitmaps.len());
        for b in &self.bitmaps {
            offsets.push(out.len() as u32);
            out.extend_from_slice(b);
        }
        out.extend_from_slice(&(self.bitmaps.len() as u32).to_le_bytes());
        for o in offsets {
            out.extend_from_slice(&o.to_le_bytes());
        }
        out
    }
}
