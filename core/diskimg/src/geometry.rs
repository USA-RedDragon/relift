//! Physical floppy geometry and the logical order of the sectors of a track.
//!
//! A geometry describes a disk whose tracks hold the same number of sectors of
//! the same size. A loaded image derives its geometry from track 0 and its
//! track table. The logical sector lookup maps a position in a track to the ID
//! of the sector that the position holds.

use crate::{
    FddType, FloppyImage,
    d88::{D88MediaType, D88Sector},
};

/// Byte count of a sector with size code 0.
pub(crate) const SMALLEST_SECTOR_SIZE: u16 = 128;

/// Byte count of a sector with the largest size code.
pub(crate) const LARGEST_SECTOR_SIZE: u16 = 16384;

/// Largest size code of a sector that a geometry describes.
pub(crate) const LARGEST_SIZE_CODE: u8 = 7;

/// The physical geometry of a floppy disk whose tracks hold the same sectors.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FloppyGeometry {
    /// Cylinder count.
    pub cylinders: u16,
    /// Head count.
    pub heads: u8,
    /// Sectors per track.
    pub sectors_per_track: u8,
    /// Bytes per sector, a power of two from 128 to 16384.
    pub sector_size: u16,
}

impl FloppyGeometry {
    /// Returns the uPD765 size code N of the sector size (sector size = 128 << N).
    pub const fn size_code(&self) -> u8 {
        (self.sector_size / SMALLEST_SECTOR_SIZE).trailing_zeros() as u8
    }
}

impl FddType {
    /// Returns the physical geometry of a blank disk of the type.
    pub const fn geometry(self) -> FloppyGeometry {
        match self {
            FddType::Hd2 => FloppyGeometry {
                cylinders: 77,
                heads: 2,
                sectors_per_track: 8,
                sector_size: 1024,
            },
            FddType::Hd2Fmt144 => FloppyGeometry {
                cylinders: 80,
                heads: 2,
                sectors_per_track: 18,
                sector_size: 512,
            },
            FddType::Dd2 => FloppyGeometry {
                cylinders: 80,
                heads: 2,
                sectors_per_track: 16,
                sector_size: 256,
            },
            FddType::Dd2Fmt720 => FloppyGeometry {
                cylinders: 80,
                heads: 2,
                sectors_per_track: 9,
                sector_size: 512,
            },
            FddType::D2 => FloppyGeometry {
                cylinders: 40,
                heads: 2,
                sectors_per_track: 16,
                sector_size: 256,
            },
        }
    }

    /// Returns the D88 media type of a blank disk of the type.
    pub const fn media_type(self) -> D88MediaType {
        match self {
            FddType::Hd2 => D88MediaType::Disk2HD,
            FddType::Hd2Fmt144 => D88MediaType::Disk2HD,
            FddType::Dd2 | FddType::Dd2Fmt720 => D88MediaType::Disk2DD,
            FddType::D2 => D88MediaType::Disk2D,
        }
    }
}

/// The media types that a nominal format applies to.
#[derive(Debug, Clone, Copy)]
enum MediaSelector {
    /// Every media type.
    Any,
    /// One media type.
    Only(D88MediaType),
}

impl MediaSelector {
    /// Returns whether the selector applies to `media_type`.
    fn matches(self, media_type: D88MediaType) -> bool {
        match self {
            MediaSelector::Any => true,
            MediaSelector::Only(selected) => selected == media_type,
        }
    }
}

/// A nominal floppy format: a track layout and the cylinder count of its disks.
#[derive(Debug, Clone, Copy)]
struct NominalFormat {
    /// Bytes per sector.
    sector_size: u16,
    /// Sectors per track.
    sectors_per_track: u8,
    /// The media types of the format.
    media: MediaSelector,
    /// Cylinder count of the format.
    cylinders: u16,
}

/// PC-98 2HD 1.25 MB: 8 sectors of 1024 bytes on 77 cylinders.
const NOMINAL_2HD_8X1024: NominalFormat = NominalFormat {
    sector_size: 1024,
    sectors_per_track: 8,
    media: MediaSelector::Any,
    cylinders: 77,
};

/// X68000 2HS and 2HDE: 9 sectors of 1024 bytes on 80 cylinders.
const NOMINAL_2HS_9X1024: NominalFormat = NominalFormat {
    sector_size: 1024,
    sectors_per_track: 9,
    media: MediaSelector::Any,
    cylinders: 80,
};

/// 2HC 1.2 MB: 15 sectors of 512 bytes on 80 cylinders.
const NOMINAL_2HC_15X512: NominalFormat = NominalFormat {
    sector_size: 512,
    sectors_per_track: 15,
    media: MediaSelector::Any,
    cylinders: 80,
};

/// 2HQ 1.44 MB: 18 sectors of 512 bytes on 80 cylinders.
const NOMINAL_2HQ_18X512: NominalFormat = NominalFormat {
    sector_size: 512,
    sectors_per_track: 18,
    media: MediaSelector::Any,
    cylinders: 80,
};

/// 2DD 640 KB: 8 sectors of 512 bytes on 80 cylinders.
const NOMINAL_2DD_8X512: NominalFormat = NominalFormat {
    sector_size: 512,
    sectors_per_track: 8,
    media: MediaSelector::Only(D88MediaType::Disk2DD),
    cylinders: 80,
};

/// 2DD 720 KB: 9 sectors of 512 bytes on 80 cylinders.
const NOMINAL_2DD_9X512: NominalFormat = NominalFormat {
    sector_size: 512,
    sectors_per_track: 9,
    media: MediaSelector::Only(D88MediaType::Disk2DD),
    cylinders: 80,
};

/// 2D 320 KB: 8 sectors of 512 bytes on 40 cylinders.
const NOMINAL_2D_8X512: NominalFormat = NominalFormat {
    sector_size: 512,
    sectors_per_track: 8,
    media: MediaSelector::Only(D88MediaType::Disk2D),
    cylinders: 40,
};

/// 2D 360 KB: 9 sectors of 512 bytes on 40 cylinders.
const NOMINAL_2D_9X512: NominalFormat = NominalFormat {
    sector_size: 512,
    sectors_per_track: 9,
    media: MediaSelector::Only(D88MediaType::Disk2D),
    cylinders: 40,
};

/// 2DD 640 KB: 16 sectors of 256 bytes on 80 cylinders.
const NOMINAL_2DD_16X256: NominalFormat = NominalFormat {
    sector_size: 256,
    sectors_per_track: 16,
    media: MediaSelector::Only(D88MediaType::Disk2DD),
    cylinders: 80,
};

/// 2D 320 KB: 16 sectors of 256 bytes on 40 cylinders.
const NOMINAL_2D_16X256: NominalFormat = NominalFormat {
    sector_size: 256,
    sectors_per_track: 16,
    media: MediaSelector::Only(D88MediaType::Disk2D),
    cylinders: 40,
};

/// Every nominal format of a container image.
const NOMINAL_FORMATS: [NominalFormat; 10] = [
    NOMINAL_2HD_8X1024,
    NOMINAL_2HS_9X1024,
    NOMINAL_2HC_15X512,
    NOMINAL_2HQ_18X512,
    NOMINAL_2DD_8X512,
    NOMINAL_2DD_9X512,
    NOMINAL_2D_8X512,
    NOMINAL_2D_9X512,
    NOMINAL_2DD_16X256,
    NOMINAL_2D_16X256,
];

/// Returns the cylinder count of the nominal format with `sector_size`,
/// `sectors_per_track` and `media_type`, or `None` outside the known formats.
fn nominal_cylinders(
    sector_size: u16,
    sectors_per_track: u8,
    media_type: D88MediaType,
) -> Option<u16> {
    NOMINAL_FORMATS
        .iter()
        .find(|format| {
            format.sector_size == sector_size
                && format.sectors_per_track == sectors_per_track
                && format.media.matches(media_type)
        })
        .map(|format| format.cylinders)
}

impl FloppyImage {
    /// Returns the physical geometry of the disk.
    ///
    /// The result is `None` for a track 0 without
    /// sectors, for a track 0 with mixed size codes, for a size code above 7
    /// and for a sector whose data length does not match its size code.
    ///
    /// The sector size and the sectors per track come from track 0. A
    /// fixed-layout format takes the cylinders from its track table. A
    /// container format takes them from the nominal format of its track 0
    /// layout and media type, and from its track table outside the known
    /// formats. The disk has 2 heads when any odd track index holds sectors.
    pub fn physical_geometry(&self) -> Option<FloppyGeometry> {
        let sectors_per_track = u8::try_from(self.disk().sector_count(0))
            .ok()
            .filter(|&count| count > 0)?;
        let size_code = self.disk().sector_at_index(0, 0)?.size_code;
        if size_code > LARGEST_SIZE_CODE {
            return None;
        }
        let sector_size = SMALLEST_SECTOR_SIZE << size_code;
        let uniform = (0..usize::from(sectors_per_track)).all(|index| {
            self.disk().sector_at_index(0, index).is_some_and(|sector| {
                sector.size_code == size_code && sector.data.len() == usize::from(sector_size)
            })
        });
        if !uniform {
            return None;
        }

        let track_slot_count = self.disk().track_slot_count();
        let double_sided = (1..track_slot_count)
            .step_by(2)
            .any(|track_index| self.disk().sector_count(track_index) > 0);
        let heads = if double_sided { 2 } else { 1 };
        let table_cylinders = u16::try_from(track_slot_count.div_ceil(2)).ok()?;
        let cylinders = if self.format.has_fixed_layout() {
            table_cylinders
        } else {
            nominal_cylinders(sector_size, sectors_per_track, self.disk().media_type)
                .unwrap_or(table_cylinders)
        };

        Some(FloppyGeometry {
            cylinders,
            heads,
            sectors_per_track,
            sector_size,
        })
    }

    /// Returns the C/H/R/N ID of the sector at position `rank` (0-based) of the
    /// track at `cylinder` and `head` in logical order, or `None` when `rank`
    /// is at or above the sectors per track of `geometry`.
    ///
    /// A track that holds exactly the sectors per track of `geometry`, all with
    /// its size code, the cylinder ID `cylinder` and distinct records, gives the
    /// ID of its sector with the `rank`-th smallest record. Any other track
    /// gives the ID with the record `rank + 1`.
    pub fn logical_sector_id(
        &self,
        geometry: &FloppyGeometry,
        cylinder: u8,
        head: u8,
        rank: usize,
    ) -> Option<(u8, u8, u8, u8)> {
        if rank >= usize::from(geometry.sectors_per_track) {
            return None;
        }
        let size_code = geometry.size_code();
        let track_index = usize::from(cylinder) * 2 + usize::from(head);
        let sector_count = self.disk().sector_count(track_index);
        if sector_count == usize::from(geometry.sectors_per_track) {
            let mut sectors: Vec<&D88Sector> = (0..sector_count)
                .filter_map(|index| self.disk().sector_at_index(track_index, index))
                .collect();
            sectors.sort_by_key(|sector| sector.record);
            let distinct_records = sectors
                .windows(2)
                .all(|pair| pair[0].record != pair[1].record);
            let matching_ids = sectors
                .iter()
                .all(|sector| sector.size_code == size_code && sector.cylinder == cylinder);
            if distinct_records && matching_ids {
                let sector = sectors[rank];
                return Some((
                    sector.cylinder,
                    sector.head,
                    sector.record,
                    sector.size_code,
                ));
            }
        }
        let record = u8::try_from(rank + 1).ok()?;
        Some((cylinder, head, record, size_code))
    }
}
