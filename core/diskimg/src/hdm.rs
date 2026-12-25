//! HDM floppy disk image format parser.
//!
//! HDM is a headerless raw sector format for PC-98 2HD floppies.
//! Fixed geometry: 77 cylinders, 2 heads, 8 sectors/track, 1024 bytes/sector.
//! Total size is always exactly 1,261,568 bytes.

use std::fmt;

use crate::d88::{D88Disk, D88MediaType, D88Sector};

pub const HDM_FILE_SIZE: usize = 1_261_568;
const CYLINDERS: u8 = 77;
const HEADS: u8 = 2;
const SECTORS_PER_TRACK: u8 = 8;
const SECTOR_SIZE: usize = 1024;
const SIZE_CODE: u8 = 3;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum HdmError {
    InvalidSize { actual: usize },
}

impl std::error::Error for HdmError {}

impl fmt::Display for HdmError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            HdmError::InvalidSize { actual } => {
                write!(
                    f,
                    "HDM image size is {actual} bytes, expected exactly {HDM_FILE_SIZE}"
                )
            }
        }
    }
}

/// Parses an HDM disk image from raw bytes.
pub fn from_bytes(data: &[u8]) -> Result<D88Disk, HdmError> {
    if data.len() != HDM_FILE_SIZE {
        return Err(HdmError::InvalidSize { actual: data.len() });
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
        D88MediaType::Disk2HD,
        track_sectors,
    ))
}

/// Serializes a `D88Disk` back into the fixed HDM raw layout
/// (77 cylinders x 2 heads x 8 sectors x 1024 bytes = 1,261,568 bytes).
///
/// Sectors are looked up by C/H/R in the fixed geometry. Missing sectors
/// or sectors with non-1024-byte data are emitted as 1024 zero bytes;
/// HDM cannot represent any other layout. This only happens when a
/// guest's FORMAT TRACK has produced an HDM-incompatible layout.
pub fn to_bytes(disk: &D88Disk) -> Vec<u8> {
    let mut out = vec![0u8; HDM_FILE_SIZE];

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

/// Returns whether `disk` can be represented without data loss as HDM.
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
