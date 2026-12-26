//! `RT_FONT` and `RT_FONTDIR`: Windows 2.0 and 3.0 raster font headers.

use crate::error::Result;
use crate::reader::{Reader, sz_at};

/// Length of the header copy kept in the font directory.
pub const FONTDIR_HEADER_LEN: usize = 113;

/// One glyph's width and the place of its bits.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Glyph {
    /// Width in pixels.
    pub width: u16,
    /// Offset of the glyph's bits in the font data.
    pub offset: u32,
}

/// A font header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FontHeader {
    /// 0x200 or 0x300.
    pub version: u16,
    /// Size of the file in bytes.
    pub size: u32,
    /// The copyright text, 60 bytes.
    pub copyright: Vec<u8>,
    /// Type word (bit 0 set for a vector font).
    pub kind: u16,
    /// Nominal point size.
    pub points: u16,
    /// Vertical resolution in dpi.
    pub vert_res: u16,
    /// Horizontal resolution in dpi.
    pub horiz_res: u16,
    /// Ascent from the top of the cell to the baseline.
    pub ascent: u16,
    /// Internal leading.
    pub internal_leading: u16,
    /// External leading.
    pub external_leading: u16,
    /// Italic.
    pub italic: bool,
    /// Underlined.
    pub underline: bool,
    /// Struck out.
    pub strike_out: bool,
    /// Weight, 400 normal and 700 bold.
    pub weight: u16,
    /// Character set.
    pub charset: u8,
    /// Width of a cell, 0 for a proportional font.
    pub pix_width: u16,
    /// Height of a cell.
    pub pix_height: u16,
    /// Pitch and family.
    pub pitch_and_family: u8,
    /// Average width.
    pub avg_width: u16,
    /// Widest glyph.
    pub max_width: u16,
    /// First character.
    pub first_char: u8,
    /// Last character.
    pub last_char: u8,
    /// Default character, relative to the first.
    pub default_char: u8,
    /// Break character, relative to the first.
    pub break_char: u8,
    /// Bytes in one row of the bitmap.
    pub width_bytes: u16,
    /// File offset of the device name, 0 for none.
    pub device_offset: u32,
    /// File offset of the face name.
    pub face_offset: u32,
    /// Pointer to the bits (run time use).
    pub bits_pointer: u32,
    /// File offset of the bits.
    pub bits_offset: u32,
}

/// A font: header, names and glyph table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Font {
    /// The header.
    pub header: FontHeader,
    /// The device name, when there is one.
    pub device: Option<Vec<u8>>,
    /// The face name.
    pub face: Vec<u8>,
    /// The glyphs from the first character to the last, then one more.
    pub glyphs: Vec<Glyph>,
}

fn header(r: &mut Reader<'_>, with_bits: bool) -> Result<FontHeader> {
    let version = r.u16()?;
    if version != 0x200 && version != 0x300 {
        return Err(r.fail("version"));
    }
    let size = r.u32()?;
    let copyright = r.bytes(60)?.to_vec();
    Ok(FontHeader {
        version,
        size,
        copyright,
        kind: r.u16()?,
        points: r.u16()?,
        vert_res: r.u16()?,
        horiz_res: r.u16()?,
        ascent: r.u16()?,
        internal_leading: r.u16()?,
        external_leading: r.u16()?,
        italic: r.u8()? != 0,
        underline: r.u8()? != 0,
        strike_out: r.u8()? != 0,
        weight: r.u16()?,
        charset: r.u8()?,
        pix_width: r.u16()?,
        pix_height: r.u16()?,
        pitch_and_family: r.u8()?,
        avg_width: r.u16()?,
        max_width: r.u16()?,
        first_char: r.u8()?,
        last_char: r.u8()?,
        default_char: r.u8()?,
        break_char: r.u8()?,
        width_bytes: r.u16()?,
        device_offset: r.u32()?,
        face_offset: r.u32()?,
        bits_pointer: r.u32()?,
        bits_offset: if with_bits { r.u32()? } else { 0 },
    })
}

/// Read a font file's header, names and glyph table.
///
/// coverage: win16/resources 8
pub fn parse_font(data: &[u8]) -> Result<Font> {
    let mut r = Reader::new(data, "font");
    let h = header(&mut r, true)?;
    if h.last_char < h.first_char {
        return Err(r.fail("character range"));
    }
    let table = if h.version == 0x300 { 148 } else { 117 };
    r.at = table;
    let count = usize::from(h.last_char - h.first_char) + 2;
    let mut glyphs = Vec::new();
    for _ in 0..count {
        let width = r.u16()?;
        let offset = if h.version == 0x300 {
            r.u32()?
        } else {
            u32::from(r.u16()?)
        };
        glyphs.push(Glyph { width, offset });
    }
    let device = if h.device_offset == 0 {
        None
    } else {
        Some(sz_at("font", data, h.device_offset as usize)?)
    };
    let face = sz_at("font", data, h.face_offset as usize)?;
    Ok(Font {
        header: h,
        device,
        face,
        glyphs,
    })
}

/// One font of the directory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FontDirEntry {
    /// The ordinal of the `RT_FONT` resource.
    pub ordinal: u16,
    /// The copy of the font's header.
    pub header: FontHeader,
    /// The device name (empty for none).
    pub device: Vec<u8>,
    /// The face name.
    pub face: Vec<u8>,
}

/// Read the font directory.
///
/// coverage: win16/resources 7
pub fn parse_fontdir(data: &[u8]) -> Result<Vec<FontDirEntry>> {
    let mut r = Reader::new(data, "font directory");
    let count = r.u16()?;
    let mut out = Vec::new();
    for _ in 0..count {
        let ordinal = r.u16()?;
        let copy = r.bytes(FONTDIR_HEADER_LEN)?;
        let mut h = Reader::new(copy, "font directory");
        let header = header(&mut h, false)?;
        let device = r.sz()?;
        let face = r.sz()?;
        out.push(FontDirEntry {
            ordinal,
            header,
            device,
            face,
        });
    }
    Ok(out)
}
