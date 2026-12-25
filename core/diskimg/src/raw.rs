//! RAW (.h0-.h4) headerless flat hard disk image parser.
//!
//! FM Towns headerless flat image of 512-byte sectors. The digit of the
//! extension names the SCSI ID by convention, and the loader ignores it. The
//! CHS geometry only fills the `HddGeometry` container. The access path is
//! purely LBA-based.

use crate::disk::{HddError, HddFormat, HddGeometry, HddImage};

/// Raw (.h0-.h4) images use a fixed 512-byte sector.
const RAW_SECTOR_SIZE: u16 = 512;

/// Synthesized head count for the raw-image geometry container.
const RAW_HEADS: u8 = 8;

/// Synthesized sectors-per-track for the raw-image geometry container.
const RAW_SECTORS_PER_TRACK: u8 = 32;

impl HddImage {
    /// Loads a headerless flat 512-byte-sector image (.h0-.h4). The SCSI path
    /// is purely LBA-based; the CHS geometry is synthesized only to fill the
    /// `HddGeometry` container. The image size must be a nonzero multiple of
    /// 128 KiB (one synthesized cylinder), which every whole-megabyte image
    /// satisfies.
    pub fn from_raw_flat(data: Vec<u8>) -> Result<Self, HddError> {
        let sectors_per_cylinder = RAW_HEADS as usize * RAW_SECTORS_PER_TRACK as usize;
        let cylinder_bytes = sectors_per_cylinder * RAW_SECTOR_SIZE as usize;
        if data.is_empty() || !data.len().is_multiple_of(cylinder_bytes) {
            return Err(HddError::InvalidGeometry {
                field: "raw image size (must be a nonzero multiple of 128 KiB)",
                value: data.len() as u32,
            });
        }
        let cylinders = data.len() / cylinder_bytes;
        if cylinders > u16::MAX as usize {
            return Err(HddError::InvalidGeometry {
                field: "raw image cylinders",
                value: cylinders as u32,
            });
        }
        let geometry = HddGeometry {
            cylinders: cylinders as u16,
            heads: RAW_HEADS,
            sectors_per_track: RAW_SECTORS_PER_TRACK,
            sector_size: RAW_SECTOR_SIZE,
        };
        Ok(Self::from_raw(geometry, HddFormat::Raw, data))
    }
}
