//! The ADF floppy image: the sector data of a whole disk, cylinder by
//! cylinder, head 0 before head 1, sectors 0 up, 512 bytes each.

use crate::error::{Error, Result};

/// Bytes per sector.
pub const SECTOR: usize = 512;
/// Heads of every Amiga floppy.
pub const HEADS: usize = 2;
/// The cylinders of a standard disk.
pub const CYLINDERS: usize = 80;
/// The most cylinders an ADF may have (some disks use 81 to 83).
pub const MAX_CYLINDERS: usize = 84;

/// The recording density.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Density {
    /// Double density: 11 sectors per track, 880 KiB.
    Double,
    /// High density: 22 sectors per track, 1760 KiB.
    High,
}

impl Density {
    /// Sectors per track.
    #[must_use]
    pub fn sectors(self) -> usize {
        match self {
            Density::Double => 11,
            Density::High => 22,
        }
    }

    /// Bytes per track.
    #[must_use]
    pub fn track_bytes(self) -> usize {
        self.sectors() * SECTOR
    }

    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Density::Double => "dd",
            Density::High => "hd",
        }
    }
}

/// A plain ADF image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Adf {
    /// The density.
    pub density: Density,
    /// The cylinders (80 for a standard disk).
    pub cylinders: usize,
    /// The sector data.
    pub data: Vec<u8>,
}

impl Adf {
    /// Take `data` as an ADF. Its length must be whole cylinders of one
    /// density, 80 to 83 of them; 1,802,240 bytes is high density.
    pub fn parse(data: Vec<u8>) -> Result<Adf> {
        if data.is_empty() {
            return Err(Error::Empty);
        }
        for density in [Density::Double, Density::High] {
            let cyl = density.track_bytes() * HEADS;
            if data.len().is_multiple_of(cyl) {
                let cylinders = data.len() / cyl;
                let ok = match density {
                    Density::Double => (CYLINDERS..MAX_CYLINDERS).contains(&cylinders),
                    Density::High => cylinders == CYLINDERS,
                };
                if ok {
                    return Ok(Adf {
                        density,
                        cylinders,
                        data,
                    });
                }
            }
        }
        Err(Error::NotThisFormat(
            "an ADF is 80 to 83 whole cylinders of 11 or 22 sectors",
        ))
    }

    /// A blank (all zero) image.
    #[must_use]
    pub fn blank(density: Density) -> Adf {
        Adf {
            density,
            cylinders: CYLINDERS,
            data: vec![0; density.track_bytes() * HEADS * CYLINDERS],
        }
    }

    /// The tracks (cylinders times heads).
    #[must_use]
    pub fn tracks(&self) -> usize {
        self.cylinders * HEADS
    }

    /// The sectors on the disk, which are the filesystem's blocks.
    #[must_use]
    pub fn blocks(&self) -> usize {
        self.data.len() / SECTOR
    }

    /// The data of track `t` (cylinder `t / 2`, head `t % 2`).
    #[must_use]
    pub fn track(&self, t: usize) -> Option<&[u8]> {
        let n = self.density.track_bytes();
        self.data.get(t * n..(t + 1) * n)
    }

    /// Sector `s` of the disk in ADF order.
    #[must_use]
    pub fn sector(&self, s: usize) -> Option<&[u8]> {
        self.data.get(s * SECTOR..(s + 1) * SECTOR)
    }
}
