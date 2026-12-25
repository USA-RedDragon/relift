//! Atari ST `.st` floppy images: the 512-byte sectors in cylinder, head,
//! sector order with no header. The layout comes from the boot sector's BIOS
//! parameter block when it matches the image size, otherwise from the size
//! alone (80 to 86 cylinders preferred over 40 to 44, two sides over one).
//! A `.st` image has no signature and its common sizes are also IMG sizes,
//! so it is chosen by the `.st` extension only.
//!
//! Layout: Atari ST BIOS documentation (the boot sector and its BPB); own
//! code. Malformed input gives an error, never a panic.

use std::fmt;

use crate::d88::{D88Disk, D88MediaType, D88Sector};

/// The bytes of one sector.
pub const SECTOR_SIZE: usize = 512;

/// The layout of a `.st` image.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct StGeometry {
    /// Cylinders.
    pub cylinders: u8,
    /// Heads, 1 or 2.
    pub heads: u8,
    /// Sectors per track.
    pub sectors: u8,
}

impl StGeometry {
    /// The bytes of an image of this layout.
    #[must_use]
    pub const fn file_size(&self) -> usize {
        self.cylinders as usize * self.heads as usize * self.sectors as usize * SECTOR_SIZE
    }
}

/// Why bytes are not a `.st` image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum StError {
    /// No layout gives this many bytes.
    UnknownSize {
        /// The byte count.
        actual: usize,
    },
}

impl std::error::Error for StError {}

impl fmt::Display for StError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            StError::UnknownSize { actual } => {
                write!(
                    f,
                    "ST image size is {actual} bytes, which matches no floppy layout"
                )
            }
        }
    }
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

/// The layout the boot sector's parameter block gives, when it is a whole
/// number of tracks of 512-byte physical sectors.
#[must_use]
pub fn bpb_geometry(boot: &[u8]) -> Option<StGeometry> {
    if boot.len() < SECTOR_SIZE {
        return None;
    }
    let bytes_per_sector = le16(boot, 11);
    let total = le16(boot, 19);
    let per_track = le16(boot, 24);
    let heads = le16(boot, 26);
    if bytes_per_sector < 512
        || !bytes_per_sector.is_multiple_of(512)
        || bytes_per_sector > 8192
        || total == 0
        || !(8..=21).contains(&per_track)
        || !(1..=2).contains(&heads)
    {
        return None;
    }
    let physical = u32::from(total) * u32::from(bytes_per_sector / 512);
    let track_sectors = u32::from(per_track) * u32::from(heads);
    if !physical.is_multiple_of(track_sectors) {
        return None;
    }
    Some(StGeometry {
        cylinders: u8::try_from(physical / track_sectors).ok()?,
        heads: heads as u8,
        sectors: per_track as u8,
    })
}

/// The layouts whose image is `len` bytes, most likely first.
#[must_use]
pub fn size_candidates(len: usize) -> Vec<StGeometry> {
    let mut out = Vec::new();
    if len == 0 || !len.is_multiple_of(SECTOR_SIZE) {
        return out;
    }
    for cylinders in (78u8..=86).chain(40..=44) {
        for heads in [2u8, 1] {
            for sectors in [9u8, 10, 11, 18, 20, 21, 8] {
                let g = StGeometry {
                    cylinders,
                    heads,
                    sectors,
                };
                if g.file_size() == len {
                    out.push(g);
                }
            }
        }
    }
    out
}

/// The layout of a `.st` image of these bytes.
#[must_use]
pub fn detect_geometry(data: &[u8]) -> Option<StGeometry> {
    bpb_geometry(data)
        .filter(|g| g.file_size() == data.len())
        .or_else(|| size_candidates(data.len()).first().copied())
}

fn media_type(g: StGeometry) -> D88MediaType {
    if g.sectors >= 15 {
        D88MediaType::Disk2HD
    } else if g.cylinders > 44 {
        D88MediaType::Disk2DD
    } else {
        D88MediaType::Disk2D
    }
}

/// Parses a `.st` image.
///
/// # Errors
///
/// No layout gives the image size.
pub fn from_bytes(data: &[u8]) -> Result<D88Disk, StError> {
    let g = detect_geometry(data).ok_or(StError::UnknownSize { actual: data.len() })?;
    let mut tracks = Vec::with_capacity(usize::from(g.cylinders) * 2);
    let mut offset = 0;
    for cylinder in 0..g.cylinders {
        for head in 0..2u8 {
            if head >= g.heads {
                tracks.push(None);
                continue;
            }
            let mut sectors = Vec::with_capacity(usize::from(g.sectors));
            for record in 1..=g.sectors {
                sectors.push(D88Sector {
                    cylinder,
                    head,
                    record,
                    size_code: 2,
                    sector_count: u16::from(g.sectors),
                    mfm_flag: 0,
                    deleted: 0,
                    status: 0,
                    reserved: [0; 5],
                    data: data[offset..offset + SECTOR_SIZE].to_vec(),
                    source_offset: Some(offset as u64),
                    extra: None,
                });
                offset += SECTOR_SIZE;
            }
            tracks.push(Some(sectors));
        }
    }
    Ok(D88Disk::from_tracks(
        String::new(),
        false,
        media_type(g),
        tracks,
    ))
}

/// The layout of a disk that holds the same 512-byte sectors 1..n on every
/// track of one or two heads, as a `.st` image does.
#[must_use]
pub fn disk_geometry(disk: &D88Disk) -> Option<StGeometry> {
    let slots = disk.track_slot_count();
    let sectors = u8::try_from(disk.sector_count(0)).ok().filter(|&n| n > 0)?;
    let heads = if (1..slots).step_by(2).any(|t| disk.sector_count(t) > 0) {
        2
    } else {
        1
    };
    let cylinders = u8::try_from(slots.div_ceil(2)).ok()?;
    for cylinder in 0..cylinders {
        for head in 0..2u8 {
            let track = usize::from(cylinder) * 2 + usize::from(head);
            let want = if head < heads {
                usize::from(sectors)
            } else {
                0
            };
            if disk.sector_count(track) != want {
                return None;
            }
            if head >= heads {
                continue;
            }
            for record in 1..=sectors {
                let s = disk.find_sector(cylinder, head, record, 2)?;
                if s.data.len() != SECTOR_SIZE || s.status != 0 || s.deleted != 0 {
                    return None;
                }
            }
        }
    }
    Some(StGeometry {
        cylinders,
        heads,
        sectors,
    })
}

/// Writes `disk` as a `.st` image; a disk [`disk_geometry`] refuses writes as
/// many whole tracks as track 0 gives, with zero fill for missing sectors.
#[must_use]
pub fn to_bytes(disk: &D88Disk) -> Vec<u8> {
    let g = disk_geometry(disk).unwrap_or(StGeometry {
        cylinders: u8::try_from(disk.track_slot_count().div_ceil(2)).unwrap_or(u8::MAX),
        heads: 2,
        sectors: u8::try_from(disk.sector_count(0)).unwrap_or(9).max(1),
    });
    let mut out = vec![0u8; g.file_size()];
    let mut offset = 0;
    for cylinder in 0..g.cylinders {
        for head in 0..g.heads {
            for record in 1..=g.sectors {
                if let Some(s) = disk.find_sector(cylinder, head, record, 2)
                    && s.data.len() == SECTOR_SIZE
                {
                    out[offset..offset + SECTOR_SIZE].copy_from_slice(&s.data);
                }
                offset += SECTOR_SIZE;
            }
        }
    }
    out
}

/// Whether `disk` can be written as `.st` without loss.
pub(crate) fn is_representable(disk: &D88Disk) -> bool {
    disk_geometry(disk).is_some()
}
