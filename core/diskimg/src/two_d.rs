//! 2D floppy disk image format parser.
//!
//! 2D is a headerless raw sector format used by early Sharp computers (the X1
//! family). Fixed geometry: 40 cylinders, 2 heads, 16 sectors/track, 256
//! bytes/sector. Total size is always exactly 327,680 bytes.

use std::fmt;

use crate::d88::{D88Disk, D88MediaType, D88Sector};

pub const TWO_D_FILE_SIZE: usize = 327_680;
const CYLINDERS: u8 = 40;
const HEADS: u8 = 2;
const SECTORS_PER_TRACK: u8 = 16;
const SECTOR_SIZE: usize = 256;
const SIZE_CODE: u8 = 1;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum TwoDError {
    InvalidSize { actual: usize },
}

impl std::error::Error for TwoDError {}

impl fmt::Display for TwoDError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            TwoDError::InvalidSize { actual } => {
                write!(
                    f,
                    "2D image size is {actual} bytes, expected exactly {TWO_D_FILE_SIZE}"
                )
            }
        }
    }
}

/// Parses a 2D disk image from raw bytes.
pub fn from_bytes(data: &[u8]) -> Result<D88Disk, TwoDError> {
    if data.len() != TWO_D_FILE_SIZE {
        return Err(TwoDError::InvalidSize { actual: data.len() });
    }

    let total_tracks = CYLINDERS as usize * HEADS as usize;
    let mut track_sectors = Vec::with_capacity(total_tracks);
    let mut offset = 0;

    for cylinder in 0..CYLINDERS {
        for head in 0..HEADS {
            let mut sectors = Vec::with_capacity(SECTORS_PER_TRACK as usize);

            for record in 1..=SECTORS_PER_TRACK {
                let sector_data = data[offset..offset + SECTOR_SIZE].to_vec();
                let data_offset = offset;
                offset += SECTOR_SIZE;

                sectors.push(D88Sector {
                    cylinder,
                    head,
                    record,
                    size_code: SIZE_CODE,
                    sector_count: SECTORS_PER_TRACK as u16,
                    mfm_flag: 0x00,
                    deleted: 0x00,
                    status: 0x00,
                    reserved: [0u8; 5],
                    data: sector_data,
                    source_offset: Some(data_offset as u64),
                    extra: None,
                });
            }

            track_sectors.push(Some(sectors));
        }
    }

    Ok(D88Disk::from_tracks(
        String::new(),
        false,
        D88MediaType::Disk2D,
        track_sectors,
    ))
}

/// Serializes a `D88Disk` back into the fixed 2D raw layout
/// (40 cylinders x 2 heads x 16 sectors x 256 bytes = 327,680 bytes).
///
/// Sectors are looked up by C/H/R in the fixed geometry. Missing sectors
/// or sectors with non-256-byte data are emitted as 256 zero bytes;
/// 2D cannot represent any other layout. This only happens when a
/// guest's FORMAT TRACK has produced a 2D-incompatible layout.
pub fn to_bytes(disk: &D88Disk) -> Vec<u8> {
    let mut out = vec![0u8; TWO_D_FILE_SIZE];

    for cylinder in 0..CYLINDERS {
        for head in 0..HEADS {
            for record in 1..=SECTORS_PER_TRACK {
                let slot_index = ((cylinder as usize) * (HEADS as usize) + (head as usize))
                    * (SECTORS_PER_TRACK as usize)
                    + ((record - 1) as usize);
                let offset = slot_index * SECTOR_SIZE;

                match disk.find_sector(cylinder, head, record, SIZE_CODE) {
                    Some(sector) if sector.data.len() == SECTOR_SIZE => {
                        out[offset..offset + SECTOR_SIZE].copy_from_slice(&sector.data);
                    }
                    _ => {}
                }
            }
        }
    }

    out
}

/// Returns whether `disk` can be represented without data loss as 2D.
pub(crate) fn is_representable(disk: &D88Disk) -> bool {
    for cylinder in 0..CYLINDERS {
        for head in 0..HEADS {
            for record in 1..=SECTORS_PER_TRACK {
                let Some(sector) = disk.find_sector(cylinder, head, record, SIZE_CODE) else {
                    return false;
                };
                if sector.data.len() != SECTOR_SIZE {
                    return false;
                }
            }
        }
    }
    true
}
