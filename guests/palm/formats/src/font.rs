//! Palm OS fonts: the `NFNT` font resource (a `FontType` header, the font
//! image, the bitmap location table and the offset/width table) and the
//! extended `nfnt` resource (a `FontTypeV2` header with one font image per
//! density). Glyphs come out as 1-bit pixels with their widths. Layouts are
//! from the Palm OS Programmer's API Reference, Fonts chapter; relift
//! never ships Palm fonts, every test font is built by [`crate::synth`].

use crate::bitmap::{DENSITY_LOW, Pixels};
use crate::error::{Error, Result};
use crate::header::{be16, be32};

/// Type `NFNT`: a single-density font.
pub const NFNT: crate::header::FourCc = crate::header::FourCc::new(b"NFNT");
/// Type `nfnt`: an extended, multi-density font.
pub const NFNT_EXTENDED: crate::header::FourCc = crate::header::FourCc::new(b"nfnt");
/// The bytes of a `FontType` header.
pub const HEADER_LEN: usize = 26;
/// The `fontType` bit of an extended font (`fntExtendedFormatMask`).
pub const EXTENDED_MASK: u16 = 0x0200;
/// The `fontType` of an application font.
pub const APP_FONT_TYPE: u16 = 0x9000;
/// The offset of the `owTLoc` field, the base of its word offset.
const OW_T_LOC_AT: usize = 16;

/// An offset/width table entry; both are -1 for a missing glyph.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CharInfo {
    /// The kerning offset; ignored by Palm OS.
    pub offset: i8,
    /// The advance width in pixels.
    pub width: i8,
}

impl CharInfo {
    /// The entry of a missing glyph.
    pub const MISSING: CharInfo = CharInfo {
        offset: -1,
        width: -1,
    };
}

/// The font image of one density.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Strike {
    /// The density: 72 for `NFNT`, any of the `nfnt` densities.
    pub density: u16,
    /// The packed image, first pixel in the high bit of each row.
    pub image: Vec<u8>,
}

/// A font resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Font {
    /// `fontType`.
    pub font_type: u16,
    /// The first character code.
    pub first_char: i16,
    /// The last character code.
    pub last_char: i16,
    /// `maxWidth`.
    pub max_width: i16,
    /// `kernMax`, 0 in Palm OS.
    pub kern_max: i16,
    /// `nDescent`, 0 in Palm OS.
    pub n_descent: i16,
    /// `fRectWidth`.
    pub f_rect_width: i16,
    /// `fRectHeight`: rows of the low-density image.
    pub f_rect_height: i16,
    /// `owTLoc`: words from this field to the offset/width table.
    pub ow_t_loc: u16,
    /// `ascent`.
    pub ascent: i16,
    /// `descent`.
    pub descent: i16,
    /// `leading`.
    pub leading: i16,
    /// `rowWords`: 16-bit words per row of the low-density image.
    pub row_words: i16,
    /// The `version` of an extended font.
    pub version: Option<i16>,
    /// The font images, one for `NFNT`, one per density for `nfnt`.
    pub strikes: Vec<Strike>,
    /// The bitmap location table: the first column of each glyph, the
    /// missing glyph and the column after it.
    pub locations: Vec<u16>,
    /// The offset/width table, the missing glyph last.
    pub widths: Vec<CharInfo>,
}

/// One glyph.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Glyph {
    /// The advance width at low density.
    pub width: i8,
    /// Whether the font's missing-glyph symbol stands in for the code.
    pub missing: bool,
    /// The pixels, 1 bit deep (1 is ink).
    pub pixels: Pixels,
}

fn need(b: &[u8], end: usize, field: &'static str) -> Result<()> {
    if b.len() < end {
        return Err(Error::FontTruncated(field));
    }
    Ok(())
}

fn i16_at(b: &[u8], at: usize) -> i16 {
    be16(b, at) as i16
}

fn scaled(v: usize, density: u16) -> usize {
    v * usize::from(density) / usize::from(DENSITY_LOW)
}

impl Font {
    /// The number of glyph codes, `lastChar - firstChar + 1`.
    #[must_use]
    pub fn count(&self) -> usize {
        usize::try_from(i32::from(self.last_char) - i32::from(self.first_char) + 1).unwrap_or(0)
    }

    /// Whether the font is the extended (`nfnt`) form.
    #[must_use]
    pub fn extended(&self) -> bool {
        self.font_type & EXTENDED_MASK != 0
    }

    /// Bytes per row of the image of `density`.
    #[must_use]
    pub fn strike_row_bytes(&self, density: u16) -> usize {
        scaled(usize::try_from(self.row_words).unwrap_or(0) * 2, density)
    }

    /// Rows of the image of `density`.
    #[must_use]
    pub fn strike_rows(&self, density: u16) -> usize {
        scaled(usize::try_from(self.f_rect_height).unwrap_or(0), density)
    }

    /// Read a font resource (`NFNT` or `nfnt`, told apart by `fontType`).
    /// The location table ends where the offset/width table starts; in
    /// `NFNT` the image fills the bytes between the header and it.
    ///
    /// coverage: palm/fonts header.font-type header.first-char header.last-char header.max-width header.kern-max header.n-descent header.f-rect-width header.f-rect-height header.ow-t-loc header.ascent header.descent header.leading header.row-words table.image table.locations table.widths extended.mask extended.version extended.density-count extended.densities density.72 density.108 density.144
    ///
    /// # Errors
    ///
    /// The resource ends early, `lastChar` is below `firstChar`, the tables
    /// overlap the header or an image has the wrong size.
    pub fn parse(b: &[u8]) -> Result<Font> {
        need(b, HEADER_LEN, "FontType")?;
        let mut f = Font {
            font_type: be16(b, 0),
            first_char: i16_at(b, 2),
            last_char: i16_at(b, 4),
            max_width: i16_at(b, 6),
            kern_max: i16_at(b, 8),
            n_descent: i16_at(b, 10),
            f_rect_width: i16_at(b, 12),
            f_rect_height: i16_at(b, 14),
            ow_t_loc: be16(b, 16),
            ascent: i16_at(b, 18),
            descent: i16_at(b, 20),
            leading: i16_at(b, 22),
            row_words: i16_at(b, 24),
            version: None,
            strikes: Vec::new(),
            locations: Vec::new(),
            widths: Vec::new(),
        };
        if f.last_char < f.first_char {
            return Err(Error::FontChars {
                first: f.first_char,
                last: f.last_char,
            });
        }
        let n = f.count();
        let ow = OW_T_LOC_AT + usize::from(f.ow_t_loc) * 2;
        let loc = ow
            .checked_sub((n + 2) * 2)
            .ok_or(Error::FontTables("location table"))?;
        let mut head = HEADER_LEN;
        let mut densities = Vec::new();
        if f.extended() {
            need(b, HEADER_LEN + 4, "FontTypeV2")?;
            f.version = Some(i16_at(b, 26));
            let count = usize::from(be16(b, 28));
            head = HEADER_LEN + 4 + count * 6;
            need(b, head, "FontDensityType")?;
            for i in 0..count {
                let at = HEADER_LEN + 4 + i * 6;
                densities.push((be16(b, at), be32(b, at + 2) as usize));
            }
        }
        if loc < head {
            return Err(Error::FontTables("location table"));
        }
        need(b, ow + (n + 1) * 2, "offset/width table")?;
        f.locations = (0..n + 2).map(|i| be16(b, loc + i * 2)).collect();
        f.widths = (0..n + 1)
            .map(|i| CharInfo {
                offset: b[ow + i * 2] as i8,
                width: b[ow + i * 2 + 1] as i8,
            })
            .collect();
        if f.extended() {
            for (density, at) in densities {
                let len = f.strike_row_bytes(density) * f.strike_rows(density);
                need(b, at + len, "font image")?;
                f.strikes.push(Strike {
                    density,
                    image: b[at..at + len].to_vec(),
                });
            }
        } else {
            let len = f.strike_row_bytes(DENSITY_LOW) * f.strike_rows(DENSITY_LOW);
            if loc - head != len {
                return Err(Error::FontTables("font image"));
            }
            f.strikes.push(Strike {
                density: DENSITY_LOW,
                image: b[head..loc].to_vec(),
            });
        }
        Ok(f)
    }

    /// The bytes of the font: header, density entries (extended), the
    /// `NFNT` image, the location table, the offset/width table ended by
    /// -1, then the `nfnt` images; `owTLoc` and the image offsets are
    /// computed.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let head = if self.extended() {
            HEADER_LEN + 4 + self.strikes.len() * 6
        } else {
            HEADER_LEN
        };
        let inline: usize = if self.extended() {
            0
        } else {
            self.strikes.first().map_or(0, |s| s.image.len())
        };
        let loc = head + inline;
        let ow = loc + self.locations.len() * 2;
        let ow_t_loc = u16::try_from((ow - OW_T_LOC_AT) / 2).unwrap_or(u16::MAX);
        let mut out = Vec::new();
        for v in [
            self.font_type as i16,
            self.first_char,
            self.last_char,
            self.max_width,
            self.kern_max,
            self.n_descent,
            self.f_rect_width,
            self.f_rect_height,
            ow_t_loc as i16,
            self.ascent,
            self.descent,
            self.leading,
            self.row_words,
        ] {
            out.extend_from_slice(&v.to_be_bytes());
        }
        let mut at = ow + self.widths.len() * 2 + 2;
        if self.extended() {
            out.extend_from_slice(&self.version.unwrap_or(1).to_be_bytes());
            out.extend_from_slice(&u16::try_from(self.strikes.len()).unwrap_or(0).to_be_bytes());
            for s in &self.strikes {
                out.extend_from_slice(&s.density.to_be_bytes());
                out.extend_from_slice(&(at as u32).to_be_bytes());
                at += s.image.len();
            }
        } else if let Some(s) = self.strikes.first() {
            out.extend_from_slice(&s.image);
        }
        for l in &self.locations {
            out.extend_from_slice(&l.to_be_bytes());
        }
        for w in &self.widths {
            out.extend_from_slice(&[w.offset as u8, w.width as u8]);
        }
        out.extend_from_slice(&[0xFF, 0xFF]);
        if self.extended() {
            for s in &self.strikes {
                out.extend_from_slice(&s.image);
            }
        }
        out
    }

    /// The strike of `density`, or the low-density one, or the first.
    #[must_use]
    pub fn strike(&self, density: u16) -> Option<&Strike> {
        self.strikes
            .iter()
            .find(|s| s.density == density)
            .or_else(|| self.strikes.iter().find(|s| s.density == DENSITY_LOW))
            .or_else(|| self.strikes.first())
    }

    /// The glyph of character `code` at `density` (the closest strike as
    /// [`Font::strike`] picks it); a code outside the font or with a -1
    /// width entry gets the missing-glyph symbol.
    ///
    /// coverage: palm/fonts glyph.missing glyph.extract
    #[must_use]
    pub fn glyph(&self, code: i16, density: u16) -> Option<Glyph> {
        let n = self.count();
        let mut i = usize::try_from(i32::from(code) - i32::from(self.first_char))
            .ok()
            .filter(|&i| i < n)
            .unwrap_or(n);
        if self.widths.get(i) == Some(&CharInfo::MISSING) {
            i = n;
        }
        let info = *self.widths.get(i)?;
        let s = self.strike(density)?;
        let x0 = scaled(usize::from(*self.locations.get(i)?), s.density);
        let x1 = scaled(usize::from(*self.locations.get(i + 1)?), s.density);
        let rb = self.strike_row_bytes(s.density);
        let rows = self.strike_rows(s.density);
        let w = x1.saturating_sub(x0);
        let mut data = Vec::with_capacity(w * rows);
        for y in 0..rows {
            for x in x0..x0 + w {
                let byte = s.image.get(y * rb + x / 8).copied().unwrap_or(0);
                data.push(u16::from((byte >> (7 - x % 8)) & 1));
            }
        }
        Some(Glyph {
            width: info.width,
            missing: i == n,
            pixels: Pixels {
                width: u16::try_from(w).unwrap_or(u16::MAX),
                height: u16::try_from(rows).unwrap_or(u16::MAX),
                depth: 1,
                data,
            },
        })
    }

    /// A font from 1-bit glyph images all `height` rows tall, starting at
    /// `first_char`; `None` glyphs are missing (-1 widths, no columns).
    /// `missing` is the missing-glyph symbol. Each glyph's width is its
    /// image width. With `densities`, the font is the extended form with
    /// one strike per density, each the low-density glyphs scaled by
    /// pixel repetition.
    ///
    /// # Errors
    ///
    /// A glyph is not `height` rows of 1 bit, or the image is wider than
    /// the location table can address.
    pub fn build(
        first_char: i16,
        ascent: i16,
        glyphs: &[Option<Pixels>],
        missing: &Pixels,
        densities: &[u16],
    ) -> Result<Font> {
        let height = missing.height;
        let all: Vec<&Pixels> = glyphs.iter().flatten().chain([missing]).collect();
        if all.iter().any(|g| g.depth != 1 || g.height != height) {
            return Err(Error::Unsupported(
                "glyphs are 1 bit deep and of one height",
            ));
        }
        let mut locations = Vec::new();
        let mut widths = Vec::new();
        let mut x = 0usize;
        for g in glyphs.iter().map(Option::as_ref).chain([Some(missing)]) {
            locations.push(u16::try_from(x).map_err(|_| Error::Unsupported("font too wide"))?);
            match g {
                Some(g) => {
                    x += usize::from(g.width);
                    widths.push(CharInfo {
                        offset: 0,
                        width: i8::try_from(g.width)
                            .map_err(|_| Error::Unsupported("glyph too wide"))?,
                    });
                }
                None => widths.push(CharInfo::MISSING),
            }
        }
        locations.push(u16::try_from(x).map_err(|_| Error::Unsupported("font too wide"))?);
        let row_words = x.div_ceil(16);
        let max = all.iter().map(|g| g.width).max().unwrap_or(0);
        let last = i16::try_from(i32::from(first_char) + glyphs.len() as i32 - 1)
            .map_err(|_| Error::Unsupported("too many glyphs"))?;
        let strike = |density: u16| {
            let s = usize::from(density);
            let rb = scaled(row_words * 2, density);
            let rows = scaled(usize::from(height), density);
            let mut image = vec![0u8; rb * rows];
            for (g, &l) in glyphs
                .iter()
                .map(Option::as_ref)
                .chain([Some(missing)])
                .zip(&locations)
            {
                let Some(g) = g else { continue };
                let x0 = scaled(usize::from(l), density);
                let x1 = scaled(usize::from(l) + usize::from(g.width), density);
                for y in 0..rows {
                    for px in x0..x1 {
                        let sy = (y * 72 / s).min(usize::from(g.height) - 1);
                        let sx = ((px - x0) * 72 / s).min(usize::from(g.width) - 1);
                        if g.at(sx as u16, sy as u16) != 0 {
                            image[y * rb + px / 8] |= 0x80 >> (px % 8);
                        }
                    }
                }
            }
            Strike { density, image }
        };
        let extended = !densities.is_empty();
        Ok(Font {
            font_type: APP_FONT_TYPE | if extended { EXTENDED_MASK } else { 0 },
            first_char,
            last_char: last,
            max_width: max as i16,
            kern_max: 0,
            n_descent: 0,
            f_rect_width: max as i16,
            f_rect_height: height as i16,
            ow_t_loc: 0,
            ascent,
            descent: height as i16 - ascent,
            leading: 0,
            row_words: row_words as i16,
            version: extended.then_some(1),
            strikes: if extended {
                densities.iter().map(|&d| strike(d)).collect()
            } else {
                vec![strike(DENSITY_LOW)]
            },
            locations,
            widths,
        }
        .normalised())
    }

    /// The font with `owTLoc` as [`Font::to_bytes`] writes it.
    #[must_use]
    pub fn normalised(mut self) -> Font {
        let b = self.to_bytes();
        self.ow_t_loc = be16(&b, OW_T_LOC_AT);
        self
    }
}
