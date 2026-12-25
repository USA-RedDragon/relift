//! BCFNT fonts: the CFNT header, the FINF font information, the TGLP glyph
//! sheets, CWDH width blocks and CMAP character maps (3dbrew "BCFNT", and
//! the structures of libctru's `font.h` that read it).
//!
//! In a file every pointer of the FINF, TGLP, CWDH and CMAP structures is a
//! byte offset from the start of the file, pointing past the section's
//! 8-byte magic and size. libctru's `fontFixPointers` adds the font's
//! address to each; the console's loader does the same for the shared font
//! and renames the magic to `CFNU`. [`Font::layout`] returns the offsets of
//! these pointer words so a loader can relocate them.

use crate::bytes::{array_at, slice, u8_at, u16_at, u32_at};
use crate::error::{Error, Result};

const HEADER: u32 = 0x14;
const FINF_SIZE: u32 = 0x20;
const VERSION: u32 = 0x0300_0000;
/// Alignment of the glyph sheets from the start of the file.
pub const SHEET_ALIGN: u32 = 0x80;

/// The width information of one glyph (`charWidthInfo_s`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct CharWidth {
    /// Horizontal offset at which the glyph is drawn.
    pub left: i8,
    /// Width of the glyph's pixels; 0 for a blank glyph, which citro2d
    /// treats as white space.
    pub glyph_width: u8,
    /// Distance to advance after the glyph.
    pub char_width: u8,
}

/// The glyph sheets (TGLP).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sheets {
    /// Width of a glyph cell.
    pub cell_width: u8,
    /// Height of a glyph cell.
    pub cell_height: u8,
    /// Rows of a cell above its baseline.
    pub baseline: u8,
    /// The largest advance of any glyph.
    pub max_char_width: u8,
    /// The PICA texture format of the sheets (`GPU_TEXCOLOR`).
    pub format: u16,
    /// Glyphs per row of a sheet.
    pub per_row: u16,
    /// Rows of glyphs per sheet.
    pub rows: u16,
    /// Sheet width in texels.
    pub width: u16,
    /// Sheet height in texels.
    pub height: u16,
    /// The tiled texture bytes of each sheet, all of one size.
    pub data: Vec<Vec<u8>>,
}

/// A CWDH block: the widths of consecutive glyphs from `first`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WidthBlock {
    /// The first glyph index of the block.
    pub first: u16,
    /// The widths of the glyphs `first..first + widths.len()`.
    pub widths: Vec<CharWidth>,
}

/// How a CMAP maps its codes to glyphs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Mapping {
    /// Code `first + i` is glyph `index + i`.
    Direct(u16),
    /// Code `first + i` is glyph `table[i]`; 0xFFFF for none.
    Table(Vec<u16>),
    /// Pairs of code and glyph.
    Scan(Vec<(u16, u16)>),
}

/// A CMAP block: the glyphs of the codes `first..=last`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CharMap {
    /// First code.
    pub first: u16,
    /// Last code.
    pub last: u16,
    /// The mapping.
    pub mapping: Mapping,
}

/// A whole font.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Font {
    /// FINF font type.
    pub font_type: u8,
    /// Distance between lines.
    pub line_feed: u8,
    /// The glyph shown for a code with none.
    pub alter_char: u16,
    /// The width of a glyph no CWDH block covers.
    pub default_width: CharWidth,
    /// FINF character encoding.
    pub encoding: u8,
    /// Font height.
    pub height: u8,
    /// Font width.
    pub width: u8,
    /// Font ascent.
    pub ascent: u8,
    /// The glyph sheets.
    pub sheets: Sheets,
    /// The CWDH blocks, in chain order.
    pub widths: Vec<WidthBlock>,
    /// The CMAP blocks, in chain order.
    pub maps: Vec<CharMap>,
}

fn put16(b: &mut Vec<u8>, v: u16) {
    b.extend_from_slice(&v.to_le_bytes());
}

fn put32(b: &mut Vec<u8>, v: u32) {
    b.extend_from_slice(&v.to_le_bytes());
}

fn set32(b: &mut [u8], at: u32, v: u32) {
    b[at as usize..at as usize + 4].copy_from_slice(&v.to_le_bytes());
}

fn pad(b: &mut Vec<u8>, align: usize) {
    while !b.len().is_multiple_of(align) {
        b.push(0);
    }
}

fn put_width(b: &mut Vec<u8>, w: CharWidth) {
    b.extend_from_slice(&[w.left as u8, w.glyph_width, w.char_width]);
}

fn width_at(bytes: &[u8], at: u64) -> Result<CharWidth> {
    let [l, g, c] = array_at::<3>(bytes, "a character width", at)?;
    Ok(CharWidth {
        left: l as i8,
        glyph_width: g,
        char_width: c,
    })
}

/// Checks that a pointer field leads to the section called `magic`.
fn section(bytes: &[u8], magic: &'static str, at: u32) -> Result<u64> {
    let at = u64::from(at);
    if at < 8 || array_at::<4>(bytes, magic, at - 8)? != *magic.as_bytes() {
        return Err(Error::BadMagic(magic));
    }
    Ok(at)
}

impl Font {
    /// The file's bytes, and the offsets of its pointer words.
    pub fn layout(&self) -> (Vec<u8>, Vec<u32>) {
        let mut b = Vec::new();
        let mut ptrs = vec![0x24, 0x28, 0x2C];
        b.extend_from_slice(b"CFNT");
        put16(&mut b, 0xFEFF);
        put16(&mut b, HEADER as u16);
        put32(&mut b, VERSION);
        put32(&mut b, 0);
        put32(
            &mut b,
            2 + self.widths.len() as u32 + self.maps.len() as u32,
        );
        b.extend_from_slice(b"FINF");
        put32(&mut b, FINF_SIZE);
        b.extend_from_slice(&[self.font_type, self.line_feed]);
        put16(&mut b, self.alter_char);
        put_width(&mut b, self.default_width);
        b.push(self.encoding);
        put32(&mut b, 0);
        put32(&mut b, 0);
        put32(&mut b, 0);
        b.extend_from_slice(&[self.height, self.width, self.ascent, 0]);

        let tglp = b.len() as u32;
        let s = &self.sheets;
        let sheet_size = s.data.first().map_or(0, Vec::len) as u32;
        b.extend_from_slice(b"TGLP");
        put32(&mut b, 0);
        b.extend_from_slice(&[s.cell_width, s.cell_height, s.baseline, s.max_char_width]);
        put32(&mut b, sheet_size);
        put16(&mut b, s.data.len() as u16);
        put16(&mut b, s.format);
        put16(&mut b, s.per_row);
        put16(&mut b, s.rows);
        put16(&mut b, s.width);
        put16(&mut b, s.height);
        ptrs.push(b.len() as u32);
        put32(&mut b, 0);
        pad(&mut b, SHEET_ALIGN as usize);
        let sheets = b.len() as u32;
        for d in &s.data {
            b.extend_from_slice(d);
        }
        pad(&mut b, 4);
        let size = b.len() as u32 - tglp;
        set32(&mut b, tglp + 4, size);
        set32(&mut b, 0x24, tglp + 8);
        set32(&mut b, tglp + 8 + 0x14, sheets);

        let mut link = 0x28;
        for w in &self.widths {
            let at = b.len() as u32;
            set32(&mut b, link, at + 8);
            if link != 0x28 {
                ptrs.push(link);
            }
            b.extend_from_slice(b"CWDH");
            put32(&mut b, 0);
            put16(&mut b, w.first);
            put16(
                &mut b,
                (w.first as usize + w.widths.len()).wrapping_sub(1) as u16,
            );
            link = b.len() as u32;
            put32(&mut b, 0);
            for x in &w.widths {
                put_width(&mut b, *x);
            }
            pad(&mut b, 4);
            let size = b.len() as u32 - at;
            set32(&mut b, at + 4, size);
        }

        let mut link = 0x2C;
        for m in &self.maps {
            let at = b.len() as u32;
            set32(&mut b, link, at + 8);
            if link != 0x2C {
                ptrs.push(link);
            }
            b.extend_from_slice(b"CMAP");
            put32(&mut b, 0);
            put16(&mut b, m.first);
            put16(&mut b, m.last);
            let method = match m.mapping {
                Mapping::Direct(_) => 0,
                Mapping::Table(_) => 1,
                Mapping::Scan(_) => 2,
            };
            put16(&mut b, method);
            put16(&mut b, 0);
            link = b.len() as u32;
            put32(&mut b, 0);
            match &m.mapping {
                Mapping::Direct(i) => put16(&mut b, *i),
                Mapping::Table(t) => t.iter().for_each(|g| put16(&mut b, *g)),
                Mapping::Scan(p) => {
                    put16(&mut b, p.len() as u16);
                    for (c, g) in p {
                        put16(&mut b, *c);
                        put16(&mut b, *g);
                    }
                }
            }
            pad(&mut b, 4);
            let size = b.len() as u32 - at;
            set32(&mut b, at + 4, size);
        }
        let len = b.len() as u32;
        set32(&mut b, 12, len);
        ptrs.sort_unstable();
        (b, ptrs)
    }

    /// The file's bytes.
    pub fn to_bytes(&self) -> Vec<u8> {
        self.layout().0
    }

    /// Reads a BCFNT file whose pointers are file offsets.
    pub fn parse(bytes: &[u8]) -> Result<Font> {
        if array_at::<4>(bytes, "CFNT", 0)? != *b"CFNT" {
            return Err(Error::BadMagic("CFNT"));
        }
        if u16_at(bytes, "CFNT", 4)? != 0xFEFF {
            return Err(Error::Unsupported("a big-endian BCFNT"));
        }
        let header = u64::from(u16_at(bytes, "CFNT", 6)?);
        if array_at::<4>(bytes, "FINF", header)? != *b"FINF" {
            return Err(Error::BadMagic("FINF"));
        }
        let f = header + 8;
        let tglp = section(bytes, "TGLP", u32_at(bytes, "FINF", f + 8)?)?;
        let cwdh = u32_at(bytes, "FINF", f + 12)?;
        let cmap = u32_at(bytes, "FINF", f + 16)?;

        let sheet_size = u32_at(bytes, "TGLP", tglp + 4)?;
        let count = u16_at(bytes, "TGLP", tglp + 8)?;
        let data_at = u32_at(bytes, "TGLP", tglp + 0x14)?;
        let mut data = Vec::new();
        for i in 0..u64::from(count) {
            let at = u64::from(data_at) + i * u64::from(sheet_size);
            data.push(slice(bytes, "a glyph sheet", at, u64::from(sheet_size))?.to_vec());
        }
        let sheets = Sheets {
            cell_width: u8_at(bytes, "TGLP", tglp)?,
            cell_height: u8_at(bytes, "TGLP", tglp + 1)?,
            baseline: u8_at(bytes, "TGLP", tglp + 2)?,
            max_char_width: u8_at(bytes, "TGLP", tglp + 3)?,
            format: u16_at(bytes, "TGLP", tglp + 10)?,
            per_row: u16_at(bytes, "TGLP", tglp + 12)?,
            rows: u16_at(bytes, "TGLP", tglp + 14)?,
            width: u16_at(bytes, "TGLP", tglp + 16)?,
            height: u16_at(bytes, "TGLP", tglp + 18)?,
            data,
        };

        let mut widths = Vec::new();
        let mut next = cwdh;
        while next != 0 {
            if widths.len() > 0x10000 {
                return Err(Error::Malformed("the CWDH chain does not end"));
            }
            let at = section(bytes, "CWDH", next)?;
            let first = u16_at(bytes, "CWDH", at)?;
            let last = u16_at(bytes, "CWDH", at + 2)?;
            if last < first {
                return Err(Error::Malformed("a CWDH block ends before it starts"));
            }
            next = u32_at(bytes, "CWDH", at + 4)?;
            let list = (0..u64::from(last - first) + 1)
                .map(|i| width_at(bytes, at + 8 + 3 * i))
                .collect::<Result<_>>()?;
            widths.push(WidthBlock {
                first,
                widths: list,
            });
        }

        let mut maps = Vec::new();
        let mut next = cmap;
        while next != 0 {
            if maps.len() > 0x10000 {
                return Err(Error::Malformed("the CMAP chain does not end"));
            }
            let at = section(bytes, "CMAP", next)?;
            let first = u16_at(bytes, "CMAP", at)?;
            let last = u16_at(bytes, "CMAP", at + 2)?;
            if last < first {
                return Err(Error::Malformed("a CMAP block ends before it starts"));
            }
            let method = u16_at(bytes, "CMAP", at + 4)?;
            next = u32_at(bytes, "CMAP", at + 8)?;
            let d = at + 12;
            let mapping = match method {
                0 => Mapping::Direct(u16_at(bytes, "CMAP", d)?),
                1 => Mapping::Table(
                    (0..u64::from(last - first) + 1)
                        .map(|i| u16_at(bytes, "CMAP", d + 2 * i))
                        .collect::<Result<_>>()?,
                ),
                2 => {
                    let n = u64::from(u16_at(bytes, "CMAP", d)?);
                    Mapping::Scan(
                        (0..n)
                            .map(|i| {
                                Ok((
                                    u16_at(bytes, "CMAP", d + 2 + 4 * i)?,
                                    u16_at(bytes, "CMAP", d + 4 + 4 * i)?,
                                ))
                            })
                            .collect::<Result<_>>()?,
                    )
                }
                _ => return Err(Error::Unsupported("a CMAP mapping method above 2")),
            };
            maps.push(CharMap {
                first,
                last,
                mapping,
            });
        }

        Ok(Font {
            font_type: u8_at(bytes, "FINF", f)?,
            line_feed: u8_at(bytes, "FINF", f + 1)?,
            alter_char: u16_at(bytes, "FINF", f + 2)?,
            default_width: width_at(bytes, f + 4)?,
            encoding: u8_at(bytes, "FINF", f + 7)?,
            height: u8_at(bytes, "FINF", f + 20)?,
            width: u8_at(bytes, "FINF", f + 21)?,
            ascent: u8_at(bytes, "FINF", f + 22)?,
            sheets,
            widths,
            maps,
        })
    }

    /// The glyph of `code` as libctru's `fontGlyphIndexFromCodePoint` finds
    /// it: the first map covering the code that has an entry for it, else
    /// the replacement glyph; `None` when there is no replacement either.
    pub fn glyph_index(&self, code: u32) -> Option<u16> {
        let mut found = 0xFFFF;
        if code < 0x10000 {
            for m in &self.maps {
                if code < u32::from(m.first) || code > u32::from(m.last) {
                    continue;
                }
                let i = (code - u32::from(m.first)) as usize;
                match &m.mapping {
                    Mapping::Direct(base) => {
                        found = base.wrapping_add(i as u16);
                        break;
                    }
                    Mapping::Table(t) => {
                        found = t.get(i).copied().unwrap_or(0xFFFF);
                        break;
                    }
                    Mapping::Scan(p) => {
                        if let Some((_, g)) = p.iter().find(|(c, _)| u32::from(*c) == code) {
                            found = *g;
                            break;
                        }
                    }
                }
            }
        }
        if found != 0xFFFF {
            Some(found)
        } else if self.alter_char != 0xFFFF {
            Some(self.alter_char)
        } else {
            None
        }
    }

    /// The width of `glyph`, as libctru's `fontGetCharWidthInfo` finds it.
    pub fn char_width(&self, glyph: u16) -> CharWidth {
        self.widths
            .iter()
            .find_map(|w| {
                glyph
                    .checked_sub(w.first)
                    .and_then(|i| w.widths.get(i as usize))
                    .copied()
            })
            .unwrap_or(self.default_width)
    }
}
