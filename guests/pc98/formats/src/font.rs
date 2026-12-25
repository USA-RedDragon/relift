//! Validation of user supplied kanji and CG font files: which layout a file
//! has and where its ANK 8x8, ANK 8x16 and kanji 16x16 regions are. Only the
//! size, the BMP header and whether each region holds any set bit are looked
//! at; the glyphs are never copied or named.
//!
//! Layouts: the V98 `FONT.ROM` of 0x46800 bytes (288768) used by the NP2
//! family, the NP2 expanded CG image of 0x84000 bytes, and the 2048x2048 1bpp
//! `font.bmp`.

use crate::error::{Error, Result};

/// Size of a V98 `FONT.ROM`.
pub const V98_SIZE: usize = 0x46800;

/// Size of the expanded CG image.
pub const CGROM_SIZE: usize = 0x84000;

/// The side of the `font.bmp` bitmap in pixels.
pub const BMP_SIDE: usize = 2048;

/// Bytes of pixel data of a `font.bmp`.
pub const BMP_DATA: usize = BMP_SIDE / 8 * BMP_SIDE;

/// Bytes before the pixel data in a `font.bmp` written with a 2-entry palette.
pub const BMP_HEADER: usize = 14 + 40 + 8;

/// The layout of a font file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FontLayout {
    /// 8x8 ANK, 8x16 ANK, then JIS rows 0x21 to 0x7C of 96 cells of 32 bytes.
    V98,
    /// The CG-ROM address space: kanji from 0x00000, ANK 8x16 at 0x80000 and
    /// ANK 8x8 at 0x82000.
    CgRom,
    /// A 2048x2048 1bpp Windows bitmap in 16x16 cells.
    Bmp,
}

impl FontLayout {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            FontLayout::V98 => "V98 FONT.ROM",
            FontLayout::CgRom => "CG-ROM image",
            FontLayout::Bmp => "font.bmp 2048x2048 1bpp",
        }
    }
}

/// What a region holds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RegionKind {
    /// 256 glyphs of 8x8, 8 bytes each.
    Ank8x8,
    /// 256 glyphs of 8x16, 16 bytes each.
    Ank8x16,
    /// 16x16 glyphs, 32 bytes each.
    Kanji16x16,
}

impl RegionKind {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            RegionKind::Ank8x8 => "ANK 8x8",
            RegionKind::Ank8x16 => "ANK 8x16",
            RegionKind::Kanji16x16 => "kanji 16x16",
        }
    }
}

/// A region of the file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FontRegion {
    /// What it holds.
    pub kind: RegionKind,
    /// File offset of the region, of the first pixel row for a bitmap.
    pub offset: usize,
    /// Bytes spanned in the file; for a bitmap, the bytes of the pixel data.
    pub len: usize,
    /// Glyph count.
    pub glyphs: usize,
    /// Whether any bit of the region is set (V98 and CG-ROM) or clear (bitmap,
    /// where ink is 0).
    pub populated: bool,
}

/// The result of checking a font file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FontInfo {
    /// The layout.
    pub layout: FontLayout,
    /// File size.
    pub size: usize,
    /// Bytes after the layout's own size, 0 for an exact file.
    pub extra: usize,
    /// The regions.
    pub regions: Vec<FontRegion>,
    /// For a bitmap: the offset of the pixel data and whether rows run bottom up.
    pub bitmap: Option<BitmapInfo>,
}

/// The bitmap facts of a `font.bmp`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BitmapInfo {
    /// File offset of the pixel data.
    pub data_offset: usize,
    /// Whether the first row in the file is the bottom row.
    pub bottom_up: bool,
    /// Whether palette entry 0 is darker than entry 1, so that ink is a 0 bit.
    pub ink_is_zero: bool,
}

fn any_set(b: &[u8]) -> bool {
    b.iter().any(|&x| x != 0)
}

fn rom_region(
    file: &[u8],
    kind: RegionKind,
    offset: usize,
    len: usize,
    glyphs: usize,
) -> FontRegion {
    FontRegion {
        kind,
        offset,
        len,
        glyphs,
        populated: file.get(offset..offset + len).is_some_and(any_set),
    }
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn bmp(file: &[u8]) -> Result<FontInfo> {
    let bad = |s: &str| Error::BadFont(format!("bitmap: {s}"));
    if file.len() < 14 + 40 {
        return Err(bad("shorter than the headers"));
    }
    if le32(file, 14) != 40 {
        return Err(bad("not a 40-byte info header"));
    }
    let width = i32::from_le_bytes([file[18], file[19], file[20], file[21]]);
    let height = i32::from_le_bytes([file[22], file[23], file[24], file[25]]);
    let planes = u16::from_le_bytes([file[26], file[27]]);
    let bpp = u16::from_le_bytes([file[28], file[29]]);
    let compression = le32(file, 30);
    if width != BMP_SIDE as i32 || height.unsigned_abs() != BMP_SIDE as u32 {
        return Err(bad("not 2048x2048"));
    }
    if planes != 1 || bpp != 1 || compression != 0 {
        return Err(bad("not uncompressed 1 bit per pixel"));
    }
    let data_offset = le32(file, 10) as usize;
    if data_offset < 14 + 40 {
        return Err(bad("pixel data starts inside the headers"));
    }
    if data_offset
        .checked_add(BMP_DATA)
        .is_none_or(|e| e > file.len())
    {
        return Err(Error::Truncated {
            what: "bitmap pixel data",
        });
    }
    let ink_is_zero = if file.len() >= 14 + 40 + 8 && data_offset >= BMP_HEADER {
        let lum =
            |at: usize| u32::from(file[at]) + u32::from(file[at + 1]) + u32::from(file[at + 2]);
        lum(54) <= lum(58)
    } else {
        true
    };
    let data = &file[data_offset..data_offset + BMP_DATA];
    let stride = BMP_SIDE / 8;
    let bottom_up = height > 0;
    let band = |first_line: usize, lines: usize, byte_from: usize, byte_len: usize| {
        (first_line..first_line + lines).any(|l| {
            let row = if bottom_up { BMP_SIDE - 1 - l } else { l };
            data[row * stride + byte_from..row * stride + byte_from + byte_len]
                .iter()
                .any(|&x| if ink_is_zero { x != 0xFF } else { x != 0 })
        })
    };
    let ank = FontRegion {
        kind: RegionKind::Ank8x16,
        offset: data_offset,
        len: BMP_DATA,
        glyphs: 256,
        populated: band(0, 16, 0, 256),
    };
    let kanji = FontRegion {
        kind: RegionKind::Kanji16x16,
        offset: data_offset,
        len: BMP_DATA,
        glyphs: 94 * 96,
        populated: band(16 * 0x21, 16 * 0x5E, 2, 0xFC),
    };
    Ok(FontInfo {
        layout: FontLayout::Bmp,
        size: file.len(),
        extra: file.len() - data_offset - BMP_DATA,
        regions: vec![ank, kanji],
        bitmap: Some(BitmapInfo {
            data_offset,
            bottom_up,
            ink_is_zero,
        }),
    })
}

/// Tells the layout of a font file and checks it.
///
/// A file starting with `BM` is a bitmap; otherwise the size decides: at
/// least 0x46800 bytes and under 0x84000 is a V98 `FONT.ROM` (the NP2 family
/// refuses shorter files and reads only the first 0x46800 bytes), and 0x84000
/// is a CG-ROM image.
///
/// # Errors
///
/// [`Error::BadFont`] when no layout fits and [`Error::Truncated`] for a
/// bitmap without all its pixel data.
pub fn check(file: &[u8]) -> Result<FontInfo> {
    if file.starts_with(b"BM") {
        return bmp(file);
    }
    if file.len() == CGROM_SIZE {
        return Ok(FontInfo {
            layout: FontLayout::CgRom,
            size: file.len(),
            extra: 0,
            regions: vec![
                rom_region(file, RegionKind::Kanji16x16, 0x00000, 0x80000, 94 * 96),
                rom_region(file, RegionKind::Ank8x16, 0x80000, 0x1000, 256),
                rom_region(file, RegionKind::Ank8x8, 0x82000, 0x1000, 256),
            ],
            bitmap: None,
        });
    }
    if file.len() >= V98_SIZE {
        return Ok(FontInfo {
            layout: FontLayout::V98,
            size: file.len(),
            extra: file.len() - V98_SIZE,
            regions: vec![
                rom_region(file, RegionKind::Ank8x8, 0x0000, 0x0800, 256),
                rom_region(file, RegionKind::Ank8x16, 0x0800, 0x1000, 256),
                rom_region(
                    file,
                    RegionKind::Kanji16x16,
                    0x1800,
                    V98_SIZE - 0x1800,
                    92 * 96,
                ),
            ],
            bitmap: None,
        });
    }
    Err(Error::BadFont(format!(
        "{} bytes: a V98 FONT.ROM is at least {V98_SIZE}, a CG-ROM image {CGROM_SIZE}, a bitmap starts with BM",
        file.len()
    )))
}
