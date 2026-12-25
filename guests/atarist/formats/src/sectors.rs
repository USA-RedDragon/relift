//! Where the FAT view reads sectors from. [`Sectors`] is any source of
//! numbered sectors by track, side and sector; [`Volume`] is the plainest
//! one, a FAT volume's bytes with its sectors in track, side, sector order
//! as the boot sector's parameter block lays them out. Floppy image
//! containers implement [`Sectors`] where they are read.

use crate::boot::BootSector;
use crate::error::{Error, Result};

/// The regular layout of a disk: tracks per side, sides, 512-byte sectors per track.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Geometry {
    /// Tracks per side.
    pub tracks: u8,
    /// Sides, 1 or 2.
    pub sides: u8,
    /// Sectors per track.
    pub sectors: u8,
}

impl Geometry {
    /// The bytes of a volume of this geometry.
    #[must_use]
    pub fn bytes(self) -> usize {
        usize::from(self.tracks) * usize::from(self.sides) * usize::from(self.sectors) * 512
    }

    /// The track, side and sector number (from 1) of logical sector `lsn`.
    #[must_use]
    pub fn chs(self, lsn: u32) -> (u8, u8, u8) {
        let spt = u32::from(self.sectors.max(1));
        let sides = u32::from(self.sides.max(1));
        let sector = (lsn % spt) as u8 + 1;
        let side = ((lsn / spt) % sides) as u8;
        let track = (lsn / (spt * sides)) as u8;
        (track, side, sector)
    }
}

/// A source of 512-byte sectors by track, side and sector number (from 1).
pub trait Sectors {
    /// The data of the sector.
    ///
    /// # Errors
    ///
    /// The sector is missing or unreadable.
    fn sector(&self, track: u8, side: u8, number: u8) -> Result<&[u8]>;
}

/// A FAT volume: the bytes of its sectors in track, side, sector order.
#[derive(Debug, Clone, Copy)]
pub struct Volume<'a> {
    bytes: &'a [u8],
    /// The layout the boot sector gives.
    pub geometry: Geometry,
}

impl<'a> Volume<'a> {
    /// A volume laid out by the parameter block of its first sector.
    ///
    /// # Errors
    ///
    /// No boot sector, a parameter block that is not a whole-track FAT12 layout, or fewer
    /// bytes than it declares.
    ///
    /// coverage: atarist/formats fs.volume
    pub fn new(bytes: &'a [u8]) -> Result<Self> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let boot = BootSector::parse(bytes)?;
        let geometry = boot.bpb.geometry().ok_or_else(|| {
            Error::invalid("boot sector", "the parameter block is not a floppy layout")
        })?;
        crate::error::need("fat volume", bytes, geometry.bytes())?;
        Ok(Volume { bytes, geometry })
    }
}

impl Sectors for Volume<'_> {
    fn sector(&self, track: u8, side: u8, number: u8) -> Result<&[u8]> {
        let g = self.geometry;
        if track >= g.tracks || side >= g.sides || number == 0 || number > g.sectors {
            return Err(Error::NoSector {
                track,
                side,
                sector: number,
            });
        }
        let lsn = (usize::from(track) * usize::from(g.sides) + usize::from(side))
            * usize::from(g.sectors)
            + usize::from(number - 1);
        Ok(&self.bytes[lsn * 512..lsn * 512 + 512])
    }
}
