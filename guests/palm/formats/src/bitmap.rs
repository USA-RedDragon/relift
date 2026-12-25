//! Palm OS bitmaps: the `BitmapType` header in versions 0 to 3, the colour
//! table, the direct-colour info, the scan line, RLE and PackBits
//! compressions, bitmap families chained by `nextDepthOffset` or
//! `nextBitmapOffset` with the dummy header in front of the high-density
//! members, the choice of a family member for a depth and density, and the
//! conversion of the pixels to RGBA with the system palettes. `Tbmp` and
//! `tAIB` resources and the icons of a web clipping are bitmap families.
//! Layouts are from the Palm OS Programmer's API Reference and Companion.

use crate::error::{Error, Result};
use crate::header::{be16, be32};

/// The bytes of a version 0, 1 or 2 header.
pub const HEADER_LEN: usize = 16;
/// The `size` of a version 3 header.
pub const HEADER_V3_LEN: u8 = 24;
/// The low (standard) density.
pub const DENSITY_LOW: u16 = 72;
/// The densities a version 3 bitmap may carry.
pub const DENSITIES: [u16; 5] = [72, 108, 144, 216, 288];
/// The `pixelSize` of the dummy header between the low-density and the
/// high-density members of a family.
pub const DUMMY_PIXEL_SIZE: u8 = 0xFF;

/// The `flags` word of a bitmap.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct BitmapFlags(pub u16);

impl BitmapFlags {
    /// `compressed`: the bits are compressed.
    pub const COMPRESSED: u16 = 0x8000;
    /// `hasColorTable`: a colour table precedes the bits.
    pub const HAS_COLOR_TABLE: u16 = 0x4000;
    /// `hasTransparency`: one colour is transparent.
    pub const HAS_TRANSPARENCY: u16 = 0x2000;
    /// `indirect`: a pointer to the bits replaces them.
    pub const INDIRECT: u16 = 0x1000;
    /// `forScreen`: system use only.
    pub const FOR_SCREEN: u16 = 0x0800;
    /// `directColor`: 16-bit RGB pixels.
    pub const DIRECT_COLOR: u16 = 0x0400;
    /// `indirectColorTable`: a pointer to the colour table replaces it.
    pub const INDIRECT_COLOR_TABLE: u16 = 0x0200;
    /// `noDither`: the blitter does not dither.
    pub const NO_DITHER: u16 = 0x0100;

    const NAMES: [(u16, &'static str); 8] = [
        (Self::COMPRESSED, "compressed"),
        (Self::HAS_COLOR_TABLE, "hasColorTable"),
        (Self::HAS_TRANSPARENCY, "hasTransparency"),
        (Self::INDIRECT, "indirect"),
        (Self::FOR_SCREEN, "forScreen"),
        (Self::DIRECT_COLOR, "directColor"),
        (Self::INDIRECT_COLOR_TABLE, "indirectColorTable"),
        (Self::NO_DITHER, "noDither"),
    ];

    /// Whether `bit` is set.
    #[must_use]
    pub fn has(self, bit: u16) -> bool {
        self.0 & bit != 0
    }

    /// The names of the set flags.
    ///
    /// coverage: palm/bitmaps flag.compressed flag.has-color-table flag.has-transparency flag.indirect flag.for-screen flag.direct-color flag.indirect-color-table flag.no-dither
    #[must_use]
    pub fn names(self) -> Vec<&'static str> {
        Self::NAMES
            .iter()
            .filter(|(b, _)| self.has(*b))
            .map(|(_, n)| *n)
            .collect()
    }
}

/// How the bits are stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Compression {
    /// Scan line: each row against the row above it (Palm OS 2.0).
    ScanLine,
    /// RLE: count and byte pairs (Palm OS 3.5).
    Rle,
    /// PackBits: TIFF PackBits on bytes, or on 16-bit words for 16-bit pixels (Palm OS 4.0).
    PackBits,
    /// Not compressed.
    None,
}

impl Compression {
    /// The `compressionType` value.
    #[must_use]
    pub fn value(self) -> u8 {
        match self {
            Compression::ScanLine => 0,
            Compression::Rle => 1,
            Compression::PackBits => 2,
            Compression::None => 0xFF,
        }
    }

    /// The compression of a `compressionType` value.
    #[must_use]
    pub fn from_value(v: u8) -> Option<Compression> {
        match v {
            0 => Some(Compression::ScanLine),
            1 => Some(Compression::Rle),
            2 => Some(Compression::PackBits),
            0xFF => Some(Compression::None),
            _ => None,
        }
    }

    /// The name used in tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Compression::ScanLine => "scanline",
            Compression::Rle => "rle",
            Compression::PackBits => "packbits",
            Compression::None => "none",
        }
    }
}

/// The `pixelFormat` of a version 3 bitmap.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PixelFormat {
    /// Palette indices, first pixel in the high bits.
    Indexed,
    /// RGB565, big-endian.
    Rgb565,
    /// RGB565, little-endian (not used by the 68k OS).
    Rgb565Le,
    /// Palette indices, little-endian (not used by the 68k OS).
    IndexedLe,
}

impl PixelFormat {
    /// The format of a `pixelFormat` value.
    ///
    /// coverage: palm/bitmaps format.indexed format.565 format.565le format.indexed-le
    #[must_use]
    pub fn from_value(v: u8) -> Option<PixelFormat> {
        match v {
            0 => Some(PixelFormat::Indexed),
            1 => Some(PixelFormat::Rgb565),
            2 => Some(PixelFormat::Rgb565Le),
            3 => Some(PixelFormat::IndexedLe),
            _ => None,
        }
    }

    /// The `pixelFormat` value.
    #[must_use]
    pub fn value(self) -> u8 {
        match self {
            PixelFormat::Indexed => 0,
            PixelFormat::Rgb565 => 1,
            PixelFormat::Rgb565Le => 2,
            PixelFormat::IndexedLe => 3,
        }
    }
}

/// An `RGBColorType`: index, red, green, blue.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rgb {
    /// The index, or unused.
    pub index: u8,
    /// Red, 0 to 255.
    pub r: u8,
    /// Green, 0 to 255.
    pub g: u8,
    /// Blue, 0 to 255.
    pub b: u8,
}

impl Rgb {
    /// The colour as an RGB565 pixel.
    #[must_use]
    pub fn to_565(self) -> u16 {
        (u16::from(self.r >> 3) << 11) | (u16::from(self.g >> 2) << 5) | u16::from(self.b >> 3)
    }
}

/// The `BitmapDirectInfoType` of a version 2 direct-colour bitmap.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DirectInfo {
    /// Bits of red per pixel.
    pub red_bits: u8,
    /// Bits of green per pixel.
    pub green_bits: u8,
    /// Bits of blue per pixel.
    pub blue_bits: u8,
    /// The reserved byte.
    pub reserved: u8,
    /// The transparent colour; its index is ignored.
    pub transparent: Rgb,
}

impl DirectInfo {
    /// The 5-6-5 info with a black transparent colour.
    pub const RGB565: DirectInfo = DirectInfo {
        red_bits: 5,
        green_bits: 6,
        blue_bits: 5,
        reserved: 0,
        transparent: Rgb {
            index: 0,
            r: 0,
            g: 0,
            b: 0,
        },
    };
}

/// One bitmap: its header, colour table, direct info and stored bits.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bitmap {
    /// Width in pixels.
    pub width: u16,
    /// Height in pixels.
    pub height: u16,
    /// Bytes per row of the uncompressed bits.
    pub row_bytes: u16,
    /// The flags.
    pub flags: BitmapFlags,
    /// The `pixelSize` field; 0 in a version 0 header means 1.
    pub pixel_size: u8,
    /// The header version, 0 to 3.
    pub version: u8,
    /// The chain field: `nextDepthOffset` in 4-byte words (versions 1 and
    /// 2) or `nextBitmapOffset` in bytes (version 3); 0 ends the family.
    pub next: u32,
    /// `transparentIndex` (version 2) or `transparentValue` (version 3).
    pub transparent: u32,
    /// The `compressionType` byte (versions 2 and 3).
    pub compression_type: u8,
    /// The `size` byte (version 3).
    pub header_size: u8,
    /// The `pixelFormat` byte (version 3).
    pub pixel_format: u8,
    /// The density (version 3; 72 for the others).
    pub density: u16,
    /// The colour table, when `hasColorTable` is set.
    pub color_table: Option<Vec<Rgb>>,
    /// The direct info of a version 2 direct-colour bitmap.
    pub direct: Option<DirectInfo>,
    /// The stored bits: the compressed stream after its size field, or the
    /// raw rows.
    pub data: Vec<u8>,
}

/// The pixels of a bitmap: one palette index or RGB565 value per pixel,
/// row by row.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Pixels {
    /// Width in pixels.
    pub width: u16,
    /// Height in pixels.
    pub height: u16,
    /// Bits per pixel: 1, 2, 4, 8 or 16.
    pub depth: u8,
    /// `width * height` values.
    pub data: Vec<u16>,
}

impl Pixels {
    /// The pixel at `x`, `y`.
    #[must_use]
    pub fn at(&self, x: u16, y: u16) -> u16 {
        self.data[usize::from(y) * usize::from(self.width) + usize::from(x)]
    }

    /// The word-aligned row length Palm uses for this width and depth.
    #[must_use]
    pub fn row_bytes(&self) -> u16 {
        row_bytes(self.width, self.depth)
    }

    /// The rows packed as Palm stores them, first pixel in the high bits,
    /// 16-bit pixels big-endian.
    #[must_use]
    pub fn pack(&self) -> Vec<u8> {
        let rb = usize::from(self.row_bytes());
        let w = usize::from(self.width);
        let mut out = vec![0; rb * usize::from(self.height)];
        for (y, row) in self.data.chunks(w.max(1)).enumerate() {
            let line = &mut out[y * rb..(y + 1) * rb];
            put_row(line, row, self.depth, false);
        }
        out
    }
}

/// The word-aligned row length for `width` pixels of `depth` bits.
#[must_use]
pub fn row_bytes(width: u16, depth: u8) -> u16 {
    let bits = u32::from(width) * u32::from(depth);
    u16::try_from(bits.div_ceil(16) * 2).unwrap_or(u16::MAX)
}

fn put_row(line: &mut [u8], row: &[u16], depth: u8, le: bool) {
    if depth == 16 {
        for (i, p) in row.iter().enumerate() {
            let b = if le { p.to_le_bytes() } else { p.to_be_bytes() };
            line[i * 2..i * 2 + 2].copy_from_slice(&b);
        }
        return;
    }
    let per = 8 / usize::from(depth);
    let mask = (1u16 << depth) - 1;
    for (i, p) in row.iter().enumerate() {
        let shift = 8 - usize::from(depth) * (i % per + 1);
        line[i / per] |= ((p & mask) as u8) << shift;
    }
}

fn get_row(line: &[u8], width: usize, depth: u8, le: bool, out: &mut Vec<u16>) {
    if depth == 16 {
        for i in 0..width {
            let b = [line[i * 2], line[i * 2 + 1]];
            out.push(if le {
                u16::from_le_bytes(b)
            } else {
                u16::from_be_bytes(b)
            });
        }
        return;
    }
    let per = 8 / usize::from(depth);
    let mask = ((1u16 << depth) - 1) as u8;
    for i in 0..width {
        let shift = 8 - usize::from(depth) * (i % per + 1);
        out.push(u16::from((line[i / per] >> shift) & mask));
    }
}

fn need(b: &[u8], end: usize, field: &'static str) -> Result<()> {
    if b.len() < end {
        return Err(Error::BitmapTruncated(field));
    }
    Ok(())
}

fn depth_of(pixel_size: u8) -> Result<u8> {
    match pixel_size {
        0 => Ok(1),
        1 | 2 | 4 | 8 | 16 => Ok(pixel_size),
        v => Err(Error::PixelSize(v)),
    }
}

impl Bitmap {
    /// Read the bitmap at the start of `b`; returns it and the bytes it
    /// takes (header, colour table, direct info, size field and bits).
    ///
    /// coverage: palm/bitmaps version.0 version.1 version.2 version.3 header.width header.height header.row-bytes header.pixel-size header.next-depth-offset header.transparent-index header.compression-type header.v3-size header.pixel-format header.density header.transparent-value header.next-bitmap-offset color-table direct-info compressed-size depth.1 depth.2 depth.4 depth.8 depth.16 density.72 density.108 density.144 density.216 density.288
    ///
    /// # Errors
    ///
    /// The bitmap ends early, has an unknown version, pixel size or
    /// density, has indirect bits or colour table, or a row is too short
    /// for its width.
    pub fn parse(b: &[u8]) -> Result<(Bitmap, usize)> {
        need(b, HEADER_LEN, "BitmapType")?;
        let width = be16(b, 0);
        let height = be16(b, 2);
        let row_bytes = be16(b, 4);
        let flags = BitmapFlags(be16(b, 6));
        let (pixel_size, version) = (b[8], b[9]);
        let mut bm = Bitmap {
            width,
            height,
            row_bytes,
            flags,
            pixel_size,
            version,
            next: 0,
            transparent: 0,
            compression_type: 0,
            header_size: 0,
            pixel_format: 0,
            density: DENSITY_LOW,
            color_table: None,
            direct: None,
            data: Vec::new(),
        };
        let mut at = match version {
            0 => {
                bm.pixel_size = 0;
                HEADER_LEN
            }
            1 => {
                bm.next = u32::from(be16(b, 10));
                HEADER_LEN
            }
            2 => {
                bm.next = u32::from(be16(b, 10));
                bm.transparent = u32::from(b[12]);
                bm.compression_type = b[13];
                HEADER_LEN
            }
            3 => {
                need(b, usize::from(HEADER_V3_LEN), "BitmapTypeV3")?;
                bm.header_size = b[10];
                bm.pixel_format = b[11];
                bm.compression_type = b[13];
                bm.density = be16(b, 14);
                bm.transparent = be32(b, 16);
                bm.next = be32(b, 20);
                if !DENSITIES.contains(&bm.density) {
                    return Err(Error::Density(bm.density));
                }
                if PixelFormat::from_value(bm.pixel_format).is_none() {
                    return Err(Error::PixelFormat(bm.pixel_format));
                }
                usize::from(bm.header_size.max(HEADER_V3_LEN))
            }
            v => return Err(Error::BitmapVersion(v)),
        };
        let depth = depth_of(bm.pixel_size)?;
        if u32::from(row_bytes) * 8 < u32::from(width) * u32::from(depth) {
            return Err(Error::RowBytes {
                row_bytes,
                width,
                depth,
            });
        }
        if flags.has(BitmapFlags::INDIRECT) {
            return Err(Error::Indirect("bits"));
        }
        if flags.has(BitmapFlags::HAS_COLOR_TABLE) && version > 0 {
            if flags.has(BitmapFlags::INDIRECT_COLOR_TABLE) {
                return Err(Error::Indirect("colour table"));
            }
            need(b, at + 2, "ColorTableType")?;
            let n = usize::from(be16(b, at) & 0x01FF);
            at += 2;
            need(b, at + n * 4, "ColorTableType entries")?;
            bm.color_table = Some(
                b[at..at + n * 4]
                    .chunks(4)
                    .map(|c| Rgb {
                        index: c[0],
                        r: c[1],
                        g: c[2],
                        b: c[3],
                    })
                    .collect(),
            );
            at += n * 4;
        }
        if version == 2 && flags.has(BitmapFlags::DIRECT_COLOR) {
            need(b, at + 8, "BitmapDirectInfoType")?;
            bm.direct = Some(DirectInfo {
                red_bits: b[at],
                green_bits: b[at + 1],
                blue_bits: b[at + 2],
                reserved: b[at + 3],
                transparent: Rgb {
                    index: b[at + 4],
                    r: b[at + 5],
                    g: b[at + 6],
                    b: b[at + 7],
                },
            });
            at += 8;
        }
        let len = if flags.has(BitmapFlags::COMPRESSED) {
            bm.compression()?;
            let (size, prefix) = if version == 3 {
                need(b, at + 4, "compressed size")?;
                (be32(b, at) as usize, 4)
            } else {
                need(b, at + 2, "compressed size")?;
                (usize::from(be16(b, at)), 2)
            };
            if size < prefix {
                return Err(Error::BitmapTruncated("compressed size"));
            }
            at += prefix;
            size - prefix
        } else {
            usize::from(row_bytes) * usize::from(height)
        };
        need(b, at + len, "bits")?;
        bm.data = b[at..at + len].to_vec();
        Ok((bm, at + len))
    }

    /// The bits per pixel.
    ///
    /// # Errors
    ///
    /// The pixel size is not 1, 2, 4, 8 or 16.
    pub fn depth(&self) -> Result<u8> {
        depth_of(self.pixel_size)
    }

    /// How the bits are stored: scan line for a compressed version 0 or 1
    /// bitmap, the `compressionType` field for versions 2 and 3.
    ///
    /// coverage: palm/bitmaps compression.none
    ///
    /// # Errors
    ///
    /// An unknown `compressionType`.
    pub fn compression(&self) -> Result<Compression> {
        if !self.flags.has(BitmapFlags::COMPRESSED) {
            return Ok(Compression::None);
        }
        if self.version < 2 {
            return Ok(Compression::ScanLine);
        }
        Compression::from_value(self.compression_type)
            .ok_or(Error::CompressionType(self.compression_type))
    }

    /// The byte offset of the next family member from the start of this
    /// one, or 0 at the end of the family.
    #[must_use]
    pub fn next_offset(&self) -> usize {
        match self.version {
            1 | 2 => self.next as usize * 4,
            3 => self.next as usize,
            _ => 0,
        }
    }

    /// The pixel format: version 3's field, RGB565 for a version 2 direct
    /// colour bitmap, indexed otherwise.
    #[must_use]
    pub fn format(&self) -> PixelFormat {
        match self.version {
            3 => PixelFormat::from_value(self.pixel_format).unwrap_or(PixelFormat::Indexed),
            _ if self.flags.has(BitmapFlags::DIRECT_COLOR) || self.pixel_size == 16 => {
                PixelFormat::Rgb565
            }
            _ => PixelFormat::Indexed,
        }
    }

    /// The uncompressed rows, `rowBytes * height` bytes.
    ///
    /// # Errors
    ///
    /// The stream overruns a row or ends early.
    pub fn rows(&self) -> Result<Vec<u8>> {
        decompress(
            self.compression()?,
            &self.data,
            usize::from(self.row_bytes),
            usize::from(self.height),
            self.depth()?,
        )
    }

    /// The pixels: palette indices, or RGB565 values for 16-bit bitmaps.
    ///
    /// # Errors
    ///
    /// As [`Bitmap::rows`]; also the little-endian indexed format.
    pub fn pixels(&self) -> Result<Pixels> {
        let depth = self.depth()?;
        let le = match self.format() {
            PixelFormat::IndexedLe => return Err(Error::PixelFormat(self.pixel_format)),
            PixelFormat::Rgb565Le => true,
            _ => false,
        };
        let rows = self.rows()?;
        let rb = usize::from(self.row_bytes);
        let w = usize::from(self.width);
        let mut data = Vec::with_capacity(w * usize::from(self.height));
        for y in 0..usize::from(self.height) {
            get_row(&rows[y * rb..(y + 1) * rb], w, depth, le, &mut data);
        }
        Ok(Pixels {
            width: self.width,
            height: self.height,
            depth,
            data,
        })
    }

    /// The transparent pixel value, when `hasTransparency` is set: an
    /// index for indexed bitmaps, an RGB565 value for 16-bit ones.
    ///
    /// coverage: palm/bitmaps transparency
    #[must_use]
    pub fn transparent_pixel(&self) -> Option<u16> {
        if !self.flags.has(BitmapFlags::HAS_TRANSPARENCY) {
            return None;
        }
        match (self.version, self.pixel_size) {
            (2, 16) => Some(self.direct.map_or(0, |d| d.transparent.to_565())),
            (3, 16) => Some((self.transparent & 0xFFFF) as u16),
            _ => Some((self.transparent & 0xFF) as u16),
        }
    }

    /// The pixels as RGBA8888, through the bitmap's colour table or the
    /// system palette of its depth; the transparent pixel gets alpha 0.
    ///
    /// # Errors
    ///
    /// As [`Bitmap::pixels`].
    pub fn rgba(&self) -> Result<Vec<u8>> {
        let p = self.pixels()?;
        let clear = self.transparent_pixel();
        let palette: Vec<[u8; 3]> = match &self.color_table {
            Some(t) => t.iter().map(|c| [c.r, c.g, c.b]).collect(),
            None => default_palette(p.depth),
        };
        let mut out = Vec::with_capacity(p.data.len() * 4);
        for &v in &p.data {
            let [r, g, b] = if p.depth == 16 {
                rgb565(v)
            } else {
                palette.get(usize::from(v)).copied().unwrap_or([0, 0, 0])
            };
            out.extend_from_slice(&[r, g, b, if clear == Some(v) { 0 } else { 255 }]);
        }
        Ok(out)
    }

    /// A bitmap of `pixels` in header `version` with `compression`;
    /// version 3 gets the low density, a 16-bit version 2 bitmap the 5-6-5
    /// direct info.
    ///
    /// # Errors
    ///
    /// Version 0 with a depth other than 1, version 0 or 1 with a
    /// compression other than scan line or none, or a 16-bit bitmap before
    /// version 2.
    pub fn build(pixels: &Pixels, version: u8, compression: Compression) -> Result<Bitmap> {
        let depth = pixels.depth;
        depth_of(depth)?;
        if version > 3 {
            return Err(Error::BitmapVersion(version));
        }
        if version == 0 && depth != 1 {
            return Err(Error::Unsupported("a version 0 bitmap is 1 bit deep"));
        }
        if version < 2 && !matches!(compression, Compression::ScanLine | Compression::None) {
            return Err(Error::Unsupported(
                "versions 0 and 1 compress with scan line only",
            ));
        }
        if version < 2 && depth == 16 {
            return Err(Error::Unsupported("16-bit pixels need version 2 or 3"));
        }
        let row_bytes = pixels.row_bytes();
        let data = compress(compression, &pixels.pack(), usize::from(row_bytes), depth);
        let mut flags = 0;
        if compression != Compression::None {
            flags |= BitmapFlags::COMPRESSED;
        }
        if depth == 16 {
            flags |= BitmapFlags::DIRECT_COLOR;
        }
        Ok(Bitmap {
            width: pixels.width,
            height: pixels.height,
            row_bytes,
            flags: BitmapFlags(flags),
            pixel_size: if version == 0 { 0 } else { depth },
            version,
            next: 0,
            transparent: 0,
            compression_type: if version >= 2 { compression.value() } else { 0 },
            header_size: if version == 3 { HEADER_V3_LEN } else { 0 },
            pixel_format: if version == 3 && depth == 16 { 1 } else { 0 },
            density: DENSITY_LOW,
            color_table: None,
            direct: (version == 2 && depth == 16).then_some(DirectInfo::RGB565),
            data,
        })
    }

    /// The bytes of the bitmap with its `next` field as stored.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = Vec::new();
        out.extend_from_slice(&self.width.to_be_bytes());
        out.extend_from_slice(&self.height.to_be_bytes());
        out.extend_from_slice(&self.row_bytes.to_be_bytes());
        out.extend_from_slice(&self.flags.0.to_be_bytes());
        match self.version {
            0 => out.resize(HEADER_LEN, 0),
            1 | 2 => {
                out.push(self.pixel_size);
                out.push(self.version);
                out.extend_from_slice(&((self.next & 0xFFFF) as u16).to_be_bytes());
                if self.version == 2 {
                    out.push((self.transparent & 0xFF) as u8);
                    out.push(self.compression_type);
                }
                out.resize(HEADER_LEN, 0);
            }
            _ => {
                out.push(self.pixel_size);
                out.push(self.version);
                out.push(self.header_size);
                out.push(self.pixel_format);
                out.push(0);
                out.push(self.compression_type);
                out.extend_from_slice(&self.density.to_be_bytes());
                out.extend_from_slice(&self.transparent.to_be_bytes());
                out.extend_from_slice(&self.next.to_be_bytes());
                out.resize(usize::from(self.header_size.max(HEADER_V3_LEN)), 0);
            }
        }
        if let Some(t) = &self.color_table {
            out.extend_from_slice(&u16::try_from(t.len()).unwrap_or(0).to_be_bytes());
            for c in t {
                out.extend_from_slice(&[c.index, c.r, c.g, c.b]);
            }
        }
        if let Some(d) = &self.direct {
            let t = d.transparent;
            out.extend_from_slice(&[
                d.red_bits,
                d.green_bits,
                d.blue_bits,
                d.reserved,
                t.index,
                t.r,
                t.g,
                t.b,
            ]);
        }
        if self.flags.has(BitmapFlags::COMPRESSED) {
            if self.version == 3 {
                out.extend_from_slice(&((self.data.len() + 4) as u32).to_be_bytes());
            } else {
                let n = u16::try_from(self.data.len() + 2).unwrap_or(u16::MAX);
                out.extend_from_slice(&n.to_be_bytes());
            }
        }
        out.extend_from_slice(&self.data);
        out
    }
}

/// The RGB888 of an RGB565 pixel, each channel widened by repeating its
/// high bits.
#[must_use]
pub fn rgb565(v: u16) -> [u8; 3] {
    let r = ((v >> 11) & 0x1F) as u8;
    let g = ((v >> 5) & 0x3F) as u8;
    let b = (v & 0x1F) as u8;
    [
        (r << 3) | (r >> 2),
        (g << 2) | (g >> 4),
        (b << 3) | (b >> 2),
    ]
}

/// The system palette of `depth` bits: white to black for 1 bit; white,
/// light grey 192, dark grey 128, black for 2 bits; sixteen greys in steps
/// of 17 from white for 4 bits; the 8-bit system palette (215 colours of a
/// 6x6x6 cube without black, ten greys, light grey, four dark colours,
/// black in the rest), none for 16 bits.
///
/// coverage: palm/bitmaps palette.1 palette.2 palette.4 palette.8
#[must_use]
pub fn default_palette(depth: u8) -> Vec<[u8; 3]> {
    match depth {
        1 => vec![[255; 3], [0; 3]],
        2 => vec![[255; 3], [192; 3], [128; 3], [0; 3]],
        4 => (0..16u8).map(|i| [255 - 17 * i; 3]).collect(),
        8 => {
            let mut p = Vec::with_capacity(256);
            for half in 0..2u8 {
                for r in 0..6u8 {
                    for b in 0..3u8 {
                        for g in 0..6u8 {
                            p.push([255 - 51 * r, 255 - 51 * g, 255 - 51 * (b + 3 * half)]);
                        }
                    }
                }
            }
            p.pop();
            for v in [17, 34, 68, 85, 119, 136, 170, 187, 221, 238, 192] {
                p.push([v, v, v]);
            }
            p.extend_from_slice(&[[128, 0, 0], [128, 0, 128], [0, 128, 0], [0, 128, 128]]);
            p.resize(256, [0, 0, 0]);
            p
        }
        _ => Vec::new(),
    }
}

/// Uncompress `data` into `height` rows of `row_bytes` bytes.
///
/// # Errors
///
/// A run overruns its row ([`Error::Overrun`]), the stream ends inside a
/// row ([`Error::Underrun`]), an RLE run has count 0, or uncompressed bits
/// are short.
pub fn decompress(
    kind: Compression,
    data: &[u8],
    row_bytes: usize,
    height: usize,
    depth: u8,
) -> Result<Vec<u8>> {
    let mut out = vec![0u8; row_bytes * height];
    let mut r = Reader {
        data,
        at: 0,
        kind,
        row: 0,
    };
    match kind {
        Compression::None => {
            if data.len() < out.len() {
                return Err(Error::Underrun {
                    compression: kind.name(),
                    row: data.len() / row_bytes.max(1),
                });
            }
            out.copy_from_slice(&data[..row_bytes * height]);
        }
        Compression::ScanLine => scanline_decode(&mut r, &mut out, row_bytes, height)?,
        Compression::Rle => rle_decode(&mut r, &mut out, row_bytes, height)?,
        Compression::PackBits => {
            let unit = if depth == 16 { 2 } else { 1 };
            packbits_decode(&mut r, &mut out, row_bytes, height, unit)?;
        }
    }
    Ok(out)
}

struct Reader<'a> {
    data: &'a [u8],
    at: usize,
    kind: Compression,
    row: usize,
}

impl Reader<'_> {
    fn take(&mut self, n: usize) -> Result<&[u8]> {
        if self.at + n > self.data.len() {
            return Err(Error::Underrun {
                compression: self.kind.name(),
                row: self.row,
            });
        }
        let v = &self.data[self.at..self.at + n];
        self.at += n;
        Ok(v)
    }

    fn overrun(&self) -> Error {
        Error::Overrun {
            compression: self.kind.name(),
            row: self.row,
        }
    }
}

/// coverage: palm/bitmaps compression.scanline
fn scanline_decode(r: &mut Reader, out: &mut [u8], rb: usize, height: usize) -> Result<()> {
    for y in 0..height {
        r.row = y;
        for j in (0..rb).step_by(8) {
            let mask = r.take(1)?[0];
            for k in 0..(rb - j).min(8) {
                let at = y * rb + j + k;
                out[at] = if y == 0 || mask & (0x80 >> k) != 0 {
                    r.take(1)?[0]
                } else {
                    out[at - rb]
                };
            }
        }
    }
    Ok(())
}

/// coverage: palm/bitmaps compression.rle
fn rle_decode(r: &mut Reader, out: &mut [u8], rb: usize, height: usize) -> Result<()> {
    for y in 0..height {
        r.row = y;
        let mut j = 0;
        while j < rb {
            let pair = r.take(2)?;
            let (n, v) = (usize::from(pair[0]), pair[1]);
            if n == 0 {
                return Err(Error::ZeroRun { row: y });
            }
            if j + n > rb {
                return Err(r.overrun());
            }
            out[y * rb + j..y * rb + j + n].fill(v);
            j += n;
        }
    }
    Ok(())
}

/// coverage: palm/bitmaps compression.packbits compression.packbits16
fn packbits_decode(
    r: &mut Reader,
    out: &mut [u8],
    rb: usize,
    height: usize,
    unit: usize,
) -> Result<()> {
    for y in 0..height {
        r.row = y;
        let mut j = 0;
        while j < rb {
            let c = r.take(1)?[0];
            match c {
                0x80 => {}
                0..0x80 => {
                    let n = (usize::from(c) + 1) * unit;
                    if j + n > rb {
                        return Err(r.overrun());
                    }
                    let v = r.take(n)?;
                    out[y * rb + j..y * rb + j + n].copy_from_slice(v);
                    j += n;
                }
                _ => {
                    let n = (257 - usize::from(c)) * unit;
                    if j + n > rb {
                        return Err(r.overrun());
                    }
                    let v = r.take(unit)?.to_vec();
                    for k in (0..n).step_by(unit) {
                        out[y * rb + j + k..y * rb + j + k + unit].copy_from_slice(&v);
                    }
                    j += n;
                }
            }
        }
    }
    Ok(())
}

/// Compress `rows` (rows of `row_bytes` bytes) with `kind`; PackBits works
/// on 16-bit words for `depth` 16. The inverse of [`decompress`].
#[must_use]
pub fn compress(kind: Compression, rows: &[u8], row_bytes: usize, depth: u8) -> Vec<u8> {
    let mut out = Vec::new();
    let lines: Vec<&[u8]> = if row_bytes == 0 {
        Vec::new()
    } else {
        rows.chunks(row_bytes).collect()
    };
    match kind {
        Compression::None => out.extend_from_slice(rows),
        Compression::ScanLine => {
            for (y, line) in lines.iter().enumerate() {
                for j in (0..row_bytes).step_by(8) {
                    let n = (row_bytes - j).min(8);
                    let mut mask = 0u8;
                    for k in 0..n {
                        if y == 0 || line[j + k] != lines[y - 1][j + k] {
                            mask |= 0x80 >> k;
                        }
                    }
                    out.push(mask);
                    for k in 0..n {
                        if mask & (0x80 >> k) != 0 {
                            out.push(line[j + k]);
                        }
                    }
                }
            }
        }
        Compression::Rle => {
            for line in lines {
                let mut j = 0;
                while j < line.len() {
                    let v = line[j];
                    let mut n = 1;
                    while j + n < line.len() && n < 255 && line[j + n] == v {
                        n += 1;
                    }
                    out.extend_from_slice(&[n as u8, v]);
                    j += n;
                }
            }
        }
        Compression::PackBits => {
            let unit = if depth == 16 { 2 } else { 1 };
            for line in lines {
                packbits_row(line, unit, &mut out);
            }
        }
    }
    out
}

fn packbits_row(line: &[u8], unit: usize, out: &mut Vec<u8>) {
    let units: Vec<&[u8]> = line.chunks(unit).collect();
    let mut i = 0;
    while i < units.len() {
        let mut run = 1;
        while i + run < units.len() && run < 128 && units[i + run] == units[i] {
            run += 1;
        }
        if run >= 2 {
            out.push((257 - run) as u8);
            out.extend_from_slice(units[i]);
            i += run;
            continue;
        }
        let start = i;
        while i < units.len()
            && i - start < 128
            && !(i + 1 < units.len() && units[i + 1] == units[i])
        {
            i += 1;
        }
        if i == start {
            i += 1;
        }
        out.push((i - start - 1) as u8);
        for u in &units[start..i] {
            out.extend_from_slice(u);
        }
    }
}

/// One entry in the chain of a family.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Entry {
    /// A bitmap.
    Bitmap(Bitmap),
    /// The dummy version 1 header with pixel size 0xFF that ends the
    /// low-density chain for older systems; the next member follows its 16
    /// bytes, whatever its stored `nextDepthOffset` says.
    Dummy {
        /// The stored `nextDepthOffset`.
        next: u16,
    },
}

/// A bitmap family: a `Tbmp` or `tAIB` resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Family {
    /// The chain in file order.
    pub entries: Vec<Entry>,
}

impl Family {
    /// Read a family by following the chain from the start of `b`.
    ///
    /// coverage: palm/bitmaps family.chain family.dummy
    ///
    /// # Errors
    ///
    /// A member is malformed or the chain leaves `b`.
    pub fn parse(b: &[u8]) -> Result<Family> {
        let mut entries = Vec::new();
        let mut at = 0;
        loop {
            if at + HEADER_LEN > b.len() {
                return Err(Error::ChainOutOfRange { offset: at });
            }
            if b[at + 9] < 3 && b[at + 9] > 0 && b[at + 8] == DUMMY_PIXEL_SIZE {
                entries.push(Entry::Dummy {
                    next: be16(b, at + 10),
                });
                at += HEADER_LEN;
                continue;
            }
            let (bm, _) = Bitmap::parse(&b[at..])?;
            let next = bm.next_offset();
            entries.push(Entry::Bitmap(bm));
            if next == 0 {
                break;
            }
            at += next;
        }
        Ok(Family { entries })
    }

    /// The bitmaps, without the dummy.
    pub fn bitmaps(&self) -> impl Iterator<Item = &Bitmap> {
        self.entries.iter().filter_map(|e| match e {
            Entry::Bitmap(b) => Some(b),
            Entry::Dummy { .. } => None,
        })
    }

    /// A family of `members` in order, with the dummy header in front of
    /// the first member above the low density and every chain field set:
    /// each member padded to 4 bytes, pointing at the entry after it, the
    /// last one 0.
    #[must_use]
    pub fn new(members: Vec<Bitmap>) -> Family {
        let mut entries = Vec::new();
        let mut dummy = false;
        for m in members {
            if !dummy && m.density > DENSITY_LOW {
                entries.push(Entry::Dummy { next: 4 });
                dummy = true;
            }
            entries.push(Entry::Bitmap(m));
        }
        let n = entries.len();
        for (i, e) in entries.iter_mut().enumerate() {
            if let Entry::Bitmap(b) = e {
                let size = b.to_bytes().len().next_multiple_of(4);
                b.next = match (i + 1 == n, b.version) {
                    (true, _) | (_, 0) => 0,
                    (false, 3) => size as u32,
                    (false, _) => (size / 4) as u32,
                };
            }
        }
        Family { entries }
    }

    /// The bytes of the family: the entries in order with their stored
    /// chain fields, each bitmap padded with zeros to 4 bytes.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = Vec::new();
        for e in &self.entries {
            match e {
                Entry::Dummy { next } => {
                    let mut d = vec![0; HEADER_LEN];
                    d[8] = DUMMY_PIXEL_SIZE;
                    d[9] = 1;
                    d[10..12].copy_from_slice(&next.to_be_bytes());
                    out.extend_from_slice(&d);
                }
                Entry::Bitmap(b) => {
                    let mut v = b.to_bytes();
                    v.resize(v.len().next_multiple_of(4), 0);
                    out.extend_from_slice(&v);
                }
            }
        }
        out
    }

    /// The member to draw in a window of `depth` bits and `density`: the
    /// Palm OS High-Density Display order. Depths are ranked by the
    /// window's depth (1: 1 2 4 8 16; 2: 2 1 4 8 16; 4: 4 2 1 8 16; 8: 8
    /// 16 4 2 1; 16: 16 8 4 2 1). A low-density window takes every
    /// low-density member before any other; any other window takes the
    /// members of its colour domain (grey 1-4 bits, colour 8-16 bits) at
    /// its density, then at low density, then the other domain the same
    /// way. Members at a third density come last.
    ///
    /// coverage: palm/bitmaps family.select
    #[must_use]
    pub fn best(&self, depth: u8, density: u16) -> Option<&Bitmap> {
        let order: &[u8] = match depth {
            1 => &[1, 2, 4, 8, 16],
            2 => &[2, 1, 4, 8, 16],
            4 => &[4, 2, 1, 8, 16],
            8 => &[8, 16, 4, 2, 1],
            _ => &[16, 8, 4, 2, 1],
        };
        let colour = |d: u8| d >= 8;
        let rank_depth = |d: u8| order.iter().position(|&o| o == d).unwrap_or(order.len());
        let rank = |b: &Bitmap| {
            let d = b.depth().unwrap_or(1);
            let at = if b.density == density {
                0
            } else if b.density == DENSITY_LOW {
                1
            } else {
                2
            };
            if density == DENSITY_LOW {
                (0, at, rank_depth(d))
            } else {
                let domain = usize::from(colour(d) != colour(depth));
                (domain, at, rank_depth(d))
            }
        };
        self.bitmaps()
            .filter(|b| b.depth().is_ok())
            .min_by_key(|b| rank(b))
    }
}
