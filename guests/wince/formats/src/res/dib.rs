//! Device independent bitmaps and the icon and cursor resources built on
//! them. A resource bitmap is a `BITMAPINFOHEADER` without a file header.
//! Depths of 1, 2 (Windows CE only), 4, 8, 16, 24 and 32 bits are decoded to
//! RGBA8, including `BI_BITFIELDS` masks such as RGB565.

use super::Error;
use super::reader::Reader;

const BI_RGB: u32 = 0;
const BI_BITFIELDS: u32 = 3;
const MAX_SIDE: u32 = 1 << 14;
const MAX_PIXELS: u64 = 1 << 26;
const MAX_GROUP: usize = 1 << 12;
const PNG_SIGNATURE: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];

/// A decoded picture: `pixels` holds `width * height` RGBA8 pixels, top row first.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Rgba {
    pub width: u32,
    pub height: u32,
    pub pixels: Vec<u8>,
}

/// A bitmap resource whose header and layout were checked.
#[derive(Debug, Clone)]
pub struct Bitmap<'a> {
    width: u32,
    height: u32,
    top_down: bool,
    bpp: u16,
    compression: u32,
    palette: Vec<[u8; 3]>,
    masks: [u32; 4],
    data: &'a [u8],
}

fn row_bytes(width: u32, bits: u32) -> usize {
    (width as usize * bits as usize).div_ceil(32) * 4
}

impl<'a> Bitmap<'a> {
    /// Reads the header and palette of a bitmap resource.
    ///
    /// coverage: wince/resources bitmap.1 bitmap.2 bitmap.4 bitmap.8 bitmap.16 bitmap.24 bitmap.32 bitmap.bitfields
    ///
    /// # Errors
    /// [`Error::Truncated`], [`Error::Malformed`] for a bad header,
    /// [`Error::Unsupported`] for a depth or compression the decoder lacks.
    pub fn parse(data: &'a [u8]) -> Result<Self, Error> {
        Self::parse_inner(data, false)
    }

    fn parse_inner(data: &'a [u8], icon: bool) -> Result<Self, Error> {
        let mut r = Reader::new(data, "bitmap");
        let header = r.u32()? as usize;
        if header < 40 {
            return Err(Error::Unsupported {
                what: "bitmap header size",
                value: header as u32,
            });
        }
        let w = r.i32()?;
        let h = r.i32()?;
        let planes = r.u16()?;
        let bpp = r.u16()?;
        let compression = r.u32()?;
        r.skip(12)?;
        let used = r.u32()? as usize;
        r.skip(4)?;
        if planes != 1 {
            return Err(r.malformed("planes is not 1"));
        }
        if !matches!(bpp, 1 | 2 | 4 | 8 | 16 | 24 | 32) {
            return Err(Error::Unsupported {
                what: "bitmap depth",
                value: u32::from(bpp),
            });
        }
        if compression != BI_RGB && compression != BI_BITFIELDS {
            return Err(Error::Unsupported {
                what: "bitmap compression",
                value: compression,
            });
        }
        if compression == BI_BITFIELDS && bpp != 16 && bpp != 32 {
            return Err(r.malformed("bit fields need 16 or 32 bits"));
        }
        if w <= 0 || h == 0 {
            return Err(r.malformed("size is empty"));
        }
        let top_down = h < 0;
        let mut height = h.unsigned_abs();
        if icon {
            height /= 2;
        }
        let width = w.unsigned_abs();
        if width > MAX_SIDE || height > MAX_SIDE || height == 0 {
            return Err(Error::Limit {
                what: "bitmap pixels",
            });
        }
        if u64::from(width) * u64::from(height) > MAX_PIXELS {
            return Err(Error::Limit {
                what: "bitmap pixels",
            });
        }
        let mut masks = match bpp {
            16 => [0x7C00, 0x03E0, 0x001F, 0],
            32 => [0x00FF_0000, 0x0000_FF00, 0x0000_00FF, 0],
            _ => [0; 4],
        };
        r.pos = 40;
        let mut pixels_at = header;
        if compression == BI_BITFIELDS {
            if header == 40 {
                masks[0] = r.u32()?;
                masks[1] = r.u32()?;
                masks[2] = r.u32()?;
                pixels_at += 12;
            } else {
                masks[0] = r.u32()?;
                masks[1] = r.u32()?;
                masks[2] = r.u32()?;
                if header >= 56 {
                    masks[3] = r.u32()?;
                }
            }
            if masks[..3].contains(&0) {
                return Err(r.malformed("a color mask is empty"));
            }
        }
        let mut palette = Vec::new();
        if bpp <= 8 {
            let all = 1usize << bpp;
            let n = if used == 0 { all } else { used };
            if n > all {
                return Err(r.malformed("palette is larger than the depth allows"));
            }
            let mut p = Reader::at(data, pixels_at, "bitmap palette");
            for _ in 0..n {
                let c = p.take(4)?;
                palette.push([c[2], c[1], c[0]]);
            }
            palette.resize(all, [0, 0, 0]);
            pixels_at = p.pos;
        }
        let rest = data.get(pixels_at..).ok_or_else(|| r.truncated())?;
        let me = Self {
            width,
            height,
            top_down,
            bpp,
            compression,
            palette,
            masks,
            data: rest,
        };
        let need = me.stride() * height as usize;
        if rest.len() < need {
            return Err(Error::Truncated {
                what: "bitmap pixels",
            });
        }
        Ok(me)
    }

    fn stride(&self) -> usize {
        row_bytes(self.width, u32::from(self.bpp))
    }

    #[must_use]
    pub fn width(&self) -> u32 {
        self.width
    }

    #[must_use]
    pub fn height(&self) -> u32 {
        self.height
    }

    #[must_use]
    pub fn bit_count(&self) -> u16 {
        self.bpp
    }

    /// Whether the pixel masks are explicit (`BI_BITFIELDS`).
    #[must_use]
    pub fn has_bitfields(&self) -> bool {
        self.compression == BI_BITFIELDS
    }

    /// Converts to RGBA8; alpha is opaque.
    ///
    /// # Errors
    /// Never fails for a bitmap that [`Bitmap::parse`] accepted; kept as a
    /// result so decoders compose.
    pub fn to_rgba(&self) -> Result<Rgba, Error> {
        Ok(self.convert(false))
    }

    fn row(&self, y: u32) -> &[u8] {
        let file_row = if self.top_down {
            y as usize
        } else {
            (self.height - 1 - y) as usize
        };
        let s = self.stride();
        &self.data[file_row * s..(file_row + 1) * s]
    }

    fn channel(v: u32, mask: u32) -> u8 {
        if mask == 0 {
            return 0;
        }
        let shift = mask.trailing_zeros();
        let bits = mask.count_ones();
        let max = (1u64 << bits) - 1;
        let val = u64::from((v & mask) >> shift);
        u8::try_from(val * 255 / max).unwrap_or(255)
    }

    fn convert(&self, keep_alpha: bool) -> Rgba {
        let mut out = Vec::with_capacity(self.width as usize * self.height as usize * 4);
        let mut masks = self.masks;
        if keep_alpha && self.bpp == 32 && self.compression == BI_RGB {
            masks[3] = 0xFF00_0000;
        }
        for y in 0..self.height {
            let row = self.row(y);
            for x in 0..self.width as usize {
                let px = match self.bpp {
                    1 | 2 | 4 | 8 => {
                        let bits = usize::from(self.bpp);
                        let per = 8 / bits;
                        let shift = 8 - bits * (x % per + 1);
                        let idx = usize::from(row[x / per] >> shift) & ((1 << bits) - 1);
                        let c = self.palette[idx];
                        [c[0], c[1], c[2], 255]
                    }
                    24 => [row[x * 3 + 2], row[x * 3 + 1], row[x * 3], 255],
                    16 => {
                        let v = u32::from(u16::from_le_bytes([row[x * 2], row[x * 2 + 1]]));
                        self.masked(v, &masks, keep_alpha)
                    }
                    _ => {
                        let v = u32::from_le_bytes([
                            row[x * 4],
                            row[x * 4 + 1],
                            row[x * 4 + 2],
                            row[x * 4 + 3],
                        ]);
                        self.masked(v, &masks, keep_alpha)
                    }
                };
                out.extend_from_slice(&px);
            }
        }
        Rgba {
            width: self.width,
            height: self.height,
            pixels: out,
        }
    }

    fn masked(&self, v: u32, masks: &[u32; 4], keep_alpha: bool) -> [u8; 4] {
        let a = if keep_alpha && masks[3] != 0 {
            Self::channel(v, masks[3])
        } else {
            255
        };
        [
            Self::channel(v, masks[0]),
            Self::channel(v, masks[1]),
            Self::channel(v, masks[2]),
            a,
        ]
    }
}

/// An icon or cursor image: a PNG kept as its bytes, or decoded pixels.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Picture {
    Png(Vec<u8>),
    Rgba(Rgba),
}

/// A decoded cursor with its hot spot.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cursor {
    pub image: Rgba,
    pub hotspot: (u16, u16),
}

/// The decoded image of a group member.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum GroupImage {
    Icon(Picture),
    Cursor(Cursor),
}

fn with_mask(bytes: &[u8]) -> Result<Rgba, Error> {
    let bmp = Bitmap::parse_inner(bytes, true)?;
    let mut rgba = bmp.convert(true);
    let xor_len = bmp.stride() * bmp.height as usize;
    let mstride = row_bytes(bmp.width, 1);
    let mask = bmp
        .data
        .get(xor_len..xor_len + mstride * bmp.height as usize)
        .ok_or(Error::Truncated { what: "icon mask" })?;
    let alpha_given = bmp.bpp == 32 && rgba.pixels.as_chunks::<4>().0.iter().any(|p| p[3] != 0);
    if !alpha_given {
        for y in 0..bmp.height as usize {
            let file_row = if bmp.top_down {
                y
            } else {
                bmp.height as usize - 1 - y
            };
            for x in 0..bmp.width as usize {
                let bit = mask[file_row * mstride + x / 8] >> (7 - x % 8) & 1;
                let px = &mut rgba.pixels[(y * bmp.width as usize + x) * 4..][..4];
                px[3] = if bit == 1 { 0 } else { 255 };
            }
        }
    }
    Ok(rgba)
}

/// Decodes an `RT_ICON` image: PNG bytes, or XOR and AND masks to RGBA.
///
/// coverage: wince/resources icon.dib icon.png
///
/// # Errors
/// The bitmap errors, plus [`Error::Truncated`] for a missing AND mask.
pub fn decode_icon(bytes: &[u8]) -> Result<Picture, Error> {
    if bytes.starts_with(&PNG_SIGNATURE) {
        png_size(bytes)?;
        return Ok(Picture::Png(bytes.to_vec()));
    }
    Ok(Picture::Rgba(with_mask(bytes)?))
}

/// Decodes an `RT_CURSOR` image: the hot spot, then XOR and AND masks.
///
/// # Errors
/// The bitmap errors, plus [`Error::Truncated`] for a missing AND mask.
pub fn decode_cursor(bytes: &[u8]) -> Result<Cursor, Error> {
    let mut r = Reader::new(bytes, "cursor");
    let hotspot = (r.u16()?, r.u16()?);
    let body = bytes.get(4..).ok_or_else(|| r.truncated())?;
    Ok(Cursor {
        image: with_mask(body)?,
        hotspot,
    })
}

/// The size in the header of a PNG.
///
/// # Errors
/// [`Error::Malformed`] when the signature or the header chunk is wrong.
pub fn png_size(png: &[u8]) -> Result<(u32, u32), Error> {
    let mut r = Reader::new(png, "png icon");
    if r.take(8)? != PNG_SIGNATURE {
        return Err(r.malformed("signature is wrong"));
    }
    r.skip(4)?;
    if r.take(4)? != b"IHDR" {
        return Err(r.malformed("first chunk is not IHDR"));
    }
    let w = r.take(4)?;
    let h = r.take(4)?;
    Ok((
        u32::from_be_bytes([w[0], w[1], w[2], w[3]]),
        u32::from_be_bytes([h[0], h[1], h[2], h[3]]),
    ))
}

/// Which kind of group a directory describes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GroupKind {
    Icon,
    Cursor,
}

/// One member of a group directory. For a cursor, `planes` and `bit_count`
/// are as stored; the hot spot is in the member image.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct GroupEntry {
    pub width: u16,
    pub height: u16,
    pub colors: u8,
    pub planes: u16,
    pub bit_count: u16,
    pub bytes: u32,
    pub id: u16,
}

/// A group directory of an `RT_GROUP_ICON` or `RT_GROUP_CURSOR` resource.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Group {
    pub kind: GroupKind,
    pub entries: Vec<GroupEntry>,
}

/// Decodes a group directory.
///
/// coverage: wince/resources group.icon group.cursor
///
/// # Errors
/// [`Error::Malformed`] when the directory type differs from `kind`,
/// [`Error::Truncated`], [`Error::Limit`] for more than 4096 members.
pub fn parse_group(data: &[u8], kind: GroupKind) -> Result<Group, Error> {
    let mut r = Reader::new(data, "icon group");
    if r.u16()? != 0 {
        return Err(r.malformed("reserved word is not 0"));
    }
    let want = match kind {
        GroupKind::Icon => 1,
        GroupKind::Cursor => 2,
    };
    if r.u16()? != want {
        return Err(r.malformed("directory type does not match the resource type"));
    }
    let count = usize::from(r.u16()?);
    if count > MAX_GROUP {
        return Err(Error::Limit {
            what: "group members",
        });
    }
    let mut entries = Vec::new();
    for _ in 0..count {
        let (width, height, colors) = match kind {
            GroupKind::Icon => {
                let w = u16::from(r.u8()?);
                let h = u16::from(r.u8()?);
                let c = r.u8()?;
                r.skip(1)?;
                (
                    if w == 0 { 256 } else { w },
                    if h == 0 { 256 } else { h },
                    c,
                )
            }
            GroupKind::Cursor => {
                let w = r.u16()?;
                let h = r.u16()?;
                (w, h / 2, 0)
            }
        };
        let (planes, bit_count) = (r.u16()?, r.u16()?);
        let bytes = r.u32()?;
        let id = r.u16()?;
        entries.push(GroupEntry {
            width,
            height,
            colors,
            planes,
            bit_count,
            bytes,
            id,
        });
    }
    Ok(Group { kind, entries })
}
