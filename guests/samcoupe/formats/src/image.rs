//! Whole-image detection and sector access: MGT, IMG and SAD.

use crate::error::{Error, Result};

/// Bytes in a SAM disk sector.
pub const SECTOR: usize = 512;
/// Size of a standard 80-track, 2-side, 10-sector MGT image.
pub const MGT_SIZE: usize = 80 * 2 * 10 * SECTOR;
/// The SAD signature at the start of the file.
pub const SAD_SIGNATURE: &[u8; 18] = b"Aley's disk backup";
/// The SAD header: the signature, then sides, tracks, sectors and sector
/// size divided by 64.
pub const SAD_HEADER: usize = 22;

/// How the sectors are ordered in the file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Layout {
    /// MGT: track 0 side 0, track 0 side 1, track 1 side 0, ...
    Mgt,
    /// IMG: all of side 0, then all of side 1.
    Img,
    /// SAD: a 22-byte header, then side by side as IMG.
    Sad,
}

impl Layout {
    /// The name used in reports.
    pub fn name(self) -> &'static str {
        match self {
            Layout::Mgt => "mgt",
            Layout::Img => "img",
            Layout::Sad => "sad",
        }
    }
}

/// The shape of a disk.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Geometry {
    /// Sides, 1 or 2.
    pub sides: u8,
    /// Tracks per side.
    pub tracks: u8,
    /// Sectors per track, numbered from 1.
    pub sectors: u8,
    /// Bytes per sector.
    pub sector_size: usize,
}

impl Geometry {
    /// The SAM's own format: 2 sides, 80 tracks, 10 sectors of 512 bytes.
    pub const SAM: Geometry = Geometry {
        sides: 2,
        tracks: 80,
        sectors: 10,
        sector_size: SECTOR,
    };

    /// Bytes of sector data the geometry holds.
    pub fn bytes(&self) -> usize {
        usize::from(self.sides)
            * usize::from(self.tracks)
            * usize::from(self.sectors)
            * self.sector_size
    }
}

/// A read disk image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image<'a> {
    /// The sector order of the file.
    pub layout: Layout,
    /// The disk's shape.
    pub geometry: Geometry,
    data: &'a [u8],
}

impl<'a> Image<'a> {
    /// Read `bytes`; `ext` (lower case, no dot) breaks the tie between MGT
    /// and IMG when the directory does not.
    ///
    /// # Errors
    ///
    /// The bytes are empty, a SAD header is cut short or malformed, or the
    /// size is not a SAM disk.
    pub fn parse(bytes: &'a [u8], ext: Option<&str>) -> Result<Image<'a>> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.starts_with(SAD_SIGNATURE) {
            return Self::sad(bytes);
        }
        if bytes.len() != MGT_SIZE {
            return Err(Error::Unsupported(format!(
                "{} bytes is not an {MGT_SIZE}-byte MGT or IMG image",
                bytes.len()
            )));
        }
        let layout = match ext {
            Some("img") => Layout::Img,
            Some("mgt" | "dsk") => Layout::Mgt,
            _ => guess_layout(bytes),
        };
        Ok(Image {
            layout,
            geometry: Geometry::SAM,
            data: bytes,
        })
    }

    fn sad(bytes: &'a [u8]) -> Result<Image<'a>> {
        if bytes.len() < SAD_HEADER {
            return Err(Error::Truncated("SAD header"));
        }
        let geometry = Geometry {
            sides: bytes[18],
            tracks: bytes[19],
            sectors: bytes[20],
            sector_size: usize::from(bytes[21]) << 6,
        };
        if geometry.sides == 0
            || geometry.sides > 2
            || geometry.tracks == 0
            || geometry.sectors == 0
            || geometry.sector_size == 0
        {
            return Err(Error::Unsupported(format!("SAD geometry {geometry:?}")));
        }
        if bytes.len() < SAD_HEADER + geometry.bytes() {
            return Err(Error::Truncated("SAD sector data"));
        }
        Ok(Image {
            layout: Layout::Sad,
            geometry,
            data: bytes,
        })
    }

    /// The bytes of the sector at `track` (bit 7 selects side 1) and
    /// `sector` (from 1).
    ///
    /// # Errors
    ///
    /// The address is outside the geometry.
    pub fn sector(&self, track: u8, sector: u8) -> Result<&'a [u8]> {
        let g = &self.geometry;
        let cyl = track & 0x7f;
        let side = track >> 7;
        if cyl >= g.tracks || side >= g.sides || sector == 0 || sector > g.sectors {
            return Err(Error::NoSector { track, sector });
        }
        let (cyl, side, s) = (usize::from(cyl), usize::from(side), usize::from(sector - 1));
        let (sides, tracks, sectors) = (
            usize::from(g.sides),
            usize::from(g.tracks),
            usize::from(g.sectors),
        );
        let index = match self.layout {
            Layout::Mgt => (cyl * sides + side) * sectors + s,
            Layout::Img | Layout::Sad => (side * tracks + cyl) * sectors + s,
        };
        let base = if self.layout == Layout::Sad {
            SAD_HEADER
        } else {
            0
        };
        let start = base + index * g.sector_size;
        self.data
            .get(start..start + g.sector_size)
            .ok_or(Error::NoSector { track, sector })
    }

    /// Whether track 4 sector 1 carries the `BOOT` signature the ROM looks
    /// for at its byte 256 (bits 5 and 7 of each letter ignored).
    pub fn bootable(&self) -> bool {
        self.sector(4, 1)
            .ok()
            .and_then(|s| s.get(256..260))
            .is_some_and(|b| b.iter().zip(b"BOOT").all(|(x, y)| x & 0x5f == *y))
    }
}

fn guess_layout(bytes: &[u8]) -> Layout {
    let chain = |off: usize| bytes.get(off..off + 2) == Some(&[4, 2][..]);
    let track = 10 * SECTOR;
    if chain(4 * 2 * track + SECTOR - 2) {
        Layout::Mgt
    } else if chain(4 * track + SECTOR - 2) {
        Layout::Img
    } else {
        Layout::Mgt
    }
}
