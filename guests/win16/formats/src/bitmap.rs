//! `RT_BITMAP`, `RT_ICON` and `RT_CURSOR`: the device-independent bitmap
//! header and palette. The pixels are kept as a slice, not decoded.

use crate::error::Result;
use crate::reader::Reader;

/// How the pixels are stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Compression {
    /// `BI_RGB`: uncompressed.
    Rgb,
    /// `BI_RLE8`: 8-bit run-length encoding.
    Rle8,
    /// `BI_RLE4`: 4-bit run-length encoding.
    Rle4,
}

/// The header of a bitmap, from either header form.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DibHeader {
    /// The header was a `BITMAPCOREHEADER` (12 bytes), not a
    /// `BITMAPINFOHEADER` (40 bytes).
    pub core: bool,
    /// Width in pixels.
    pub width: i32,
    /// Height in pixels; negative for a top-down bitmap. An icon or cursor
    /// counts its colour image and its mask together.
    pub height: i32,
    /// Planes.
    pub planes: u16,
    /// Bits per pixel.
    pub bit_count: u16,
    /// Compression.
    pub compression: Compression,
    /// Size of the pixels in bytes, 0 when not given.
    pub image_size: u32,
    /// Palette entries used, 0 for all.
    pub colors_used: u32,
}

/// A bitmap: header, palette bytes and pixel bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dib<'a> {
    /// The header.
    pub header: DibHeader,
    /// The number of palette entries.
    pub palette_len: usize,
    /// The palette: 3-byte entries (B, G, R) for a core header, else 4-byte
    /// entries (B, G, R, 0).
    pub palette: &'a [u8],
    /// Everything after the palette.
    pub pixels: &'a [u8],
}

/// A cursor image: a hotspot, then a bitmap.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CursorImage<'a> {
    /// Hotspot x.
    pub hotspot_x: u16,
    /// Hotspot y.
    pub hotspot_y: u16,
    /// The image.
    pub dib: Dib<'a>,
}

fn dib<'a>(data: &'a [u8], kind: &'static str) -> Result<Dib<'a>> {
    let mut r = Reader::new(data, kind);
    let size = r.u32()?;
    let header = match size {
        12 => {
            let width = i32::from(r.u16()?);
            let height = i32::from(r.u16()?);
            DibHeader {
                core: true,
                width,
                height,
                planes: r.u16()?,
                bit_count: r.u16()?,
                compression: Compression::Rgb,
                image_size: 0,
                colors_used: 0,
            }
        }
        40 => {
            let width = r.u32()? as i32;
            let height = r.u32()? as i32;
            let planes = r.u16()?;
            let bit_count = r.u16()?;
            let compression = match r.u32()? {
                0 => Compression::Rgb,
                1 => Compression::Rle8,
                2 => Compression::Rle4,
                _ => return Err(r.fail("compression")),
            };
            let image_size = r.u32()?;
            r.bytes(8)?;
            let colors_used = r.u32()?;
            r.bytes(4)?;
            DibHeader {
                core: false,
                width,
                height,
                planes,
                bit_count,
                compression,
                image_size,
                colors_used,
            }
        }
        _ => return Err(r.fail("header size")),
    };
    let palette_len = if header.colors_used > 0 {
        usize::try_from(header.colors_used).map_err(|_| r.fail("palette size"))?
    } else if header.bit_count <= 8 && header.bit_count > 0 {
        1usize << header.bit_count
    } else {
        0
    };
    let entry = if header.core { 3 } else { 4 };
    let palette_size = palette_len
        .checked_mul(entry)
        .ok_or_else(|| r.fail("palette size"))?;
    let palette = r.bytes(palette_size)?;
    let pixels = &data[r.at..];
    Ok(Dib {
        header,
        palette_len,
        palette,
        pixels,
    })
}

/// Read a bitmap resource.
///
/// coverage: win16/resources 2
pub fn parse_bitmap(data: &[u8]) -> Result<Dib<'_>> {
    dib(data, "bitmap")
}

/// Read an icon image resource.
///
/// coverage: win16/resources 3
pub fn parse_icon(data: &[u8]) -> Result<Dib<'_>> {
    dib(data, "icon")
}

/// Read a cursor image resource.
///
/// coverage: win16/resources 1
pub fn parse_cursor(data: &[u8]) -> Result<CursorImage<'_>> {
    let mut r = Reader::new(data, "cursor");
    let hotspot_x = r.u16()?;
    let hotspot_y = r.u16()?;
    Ok(CursorImage {
        hotspot_x,
        hotspot_y,
        dib: dib(&data[r.at..], "cursor")?,
    })
}
