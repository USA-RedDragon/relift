//! Hard disk images: the geometry, the container format and the sector data
//! of an HDI, NHD, THD or raw flat image, with the header kept verbatim so
//! `to_bytes` returns the parsed file byte for byte.
//!
//! Supported formats:
//! - **NHD** (.nhd): T98-Next format with a "T98HDDIMAGE.R0" signature and a
//!   512-byte header carrying full CHS + sector-size geometry.
//! - **HDI** (.hdi): Anex86 format with a compact 32-byte geometry header.
//! - **THD** (.thd): original T98 format with a 256-byte header; heads/SPT/
//!   sector-size are fixed SASI geometry.
//! - **RAW** (.h0-.h4): headerless flat 512-byte-sector image; the extension
//!   digit is the SCSI drive index.
//! - **HDD** (.hdd): headerless flat AT/IDE image with the classic
//!   16 head x 63 SPT x 512-byte translation geometry.

pub(crate) use crate::error::HddError;
use crate::{hdi, nhd, thd};

/// Legacy SENSE (INT 1Bh Function 04h) return values per SASI HDD type index.
const SASI_LEGACY_SENSE: [u8; 7] = [0x00, 0x01, 0x02, 0x03, 0x04, 0x04, 0x05];

/// New SENSE (INT 1Bh Function 84h) return values per SASI HDD type index.
const SASI_NEW_SENSE: [u8; 7] = [0x00, 0x01, 0x02, 0x03, 0x05, 0x05, 0x07];

/// Standard SASI HDD geometry presets (sectors, heads, cylinders).
const SASI_HDD_TYPES: [(u8, u8, u16); 7] = [
    (33, 4, 153),
    (33, 4, 310),
    (33, 6, 310),
    (33, 8, 310),
    (33, 4, 615),
    (33, 6, 615),
    (33, 8, 615),
];

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HddGeometry {
    /// Number of cylinders.
    pub cylinders: u16,
    /// Number of heads (surfaces).
    pub heads: u8,
    /// Number of sectors per track.
    pub sectors_per_track: u8,
    /// Bytes per sector.
    pub sector_size: u16,
}

impl HddGeometry {
    /// Total number of sectors on the disk.
    pub fn total_sectors(&self) -> u32 {
        self.cylinders as u32 * self.heads as u32 * self.sectors_per_track as u32
    }

    /// Total data size in bytes (excluding any image header).
    pub fn total_bytes(&self) -> u64 {
        self.total_sectors() as u64 * self.sector_size as u64
    }

    /// Returns the SASI media type index (0-6) if this geometry matches a
    /// standard SASI HDD type, or `None` if it does not.
    pub fn sasi_media_type(&self) -> Option<u8> {
        if self.sector_size != 256 {
            return None;
        }
        SASI_HDD_TYPES
            .iter()
            .position(|&(spt, heads, cyls)| {
                self.sectors_per_track == spt && self.heads == heads && self.cylinders == cyls
            })
            .map(|i| i as u8)
    }

    /// Returns the legacy SENSE (INT 1Bh Function 04h) capacity code.
    pub fn sasi_legacy_sense_type(&self) -> Option<u8> {
        self.sasi_media_type()
            .map(|i| SASI_LEGACY_SENSE[i as usize])
    }

    /// Returns the new SENSE (INT 1Bh Function 84h) capacity code.
    pub fn sasi_new_sense_type(&self) -> Option<u8> {
        self.sasi_media_type().map(|i| SASI_NEW_SENSE[i as usize])
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HddFormat {
    /// T98Next (.nhd).
    Nhd,
    /// Anex86 (.hdi).
    Hdi,
    /// Original T98 (.thd).
    Thd,
    /// Headerless flat 512-byte-sector image (FM Towns .h0-.h4).
    Raw,
    /// Headerless flat AT IDE image with 16 head x 63 sector geometry (.hdd).
    AtFlat,
}

#[derive(Debug, Clone)]
pub struct HddImage {
    /// Disk geometry.
    pub geometry: HddGeometry,
    /// Original image format.
    pub format: HddFormat,
    pub(crate) data: Vec<u8>,
    /// Verbatim copy of the source-image header. `to_bytes` emits
    /// `header_bytes ++ data`.
    pub(crate) header_bytes: Vec<u8>,
}

impl HddImage {
    /// Creates an HDD image from raw components (for testing and programmatic creation).
    pub fn from_raw(geometry: HddGeometry, format: HddFormat, data: Vec<u8>) -> Self {
        let header_bytes = synthesize_default_header(format, geometry);
        Self {
            geometry,
            format,
            data,
            header_bytes,
        }
    }

    /// Returns the raw sector data.
    pub fn data(&self) -> &[u8] {
        &self.data
    }

    /// Returns a human-readable format name.
    pub fn format_name(&self) -> &'static str {
        match self.format {
            HddFormat::Nhd => "NHD",
            HddFormat::Hdi => "HDI",
            HddFormat::Thd => "THD",
            HddFormat::Raw => "RAW",
            HddFormat::AtFlat => "AT flat",
        }
    }

    /// Reads sector data at the given LBA.
    pub fn read_sector(&self, lba: u32) -> Option<&[u8]> {
        if lba >= self.geometry.total_sectors() {
            return None;
        }
        let offset = lba as usize * self.geometry.sector_size as usize;
        let end = offset + self.geometry.sector_size as usize;
        if end > self.data.len() {
            return None;
        }
        Some(&self.data[offset..end])
    }

    /// Writes sector data at the given LBA. Returns `false` if LBA is out of range
    /// or `data` length does not match the sector size.
    pub fn write_sector(&mut self, lba: u32, sector_data: &[u8]) -> bool {
        if lba >= self.geometry.total_sectors() {
            return false;
        }
        if sector_data.len() != self.geometry.sector_size as usize {
            return false;
        }
        let offset = lba as usize * self.geometry.sector_size as usize;
        let end = offset + self.geometry.sector_size as usize;
        if end > self.data.len() {
            return false;
        }
        self.data[offset..end].copy_from_slice(sector_data);
        true
    }

    /// Formats a track of `sectors_per_track` sectors starting at the given
    /// LBA by filling its sectors with 0xE5.
    pub fn format_track(&mut self, start_lba: u32, sectors_per_track: u8) -> bool {
        for i in 0..u32::from(sectors_per_track) {
            let lba = start_lba + i;
            if lba >= self.geometry.total_sectors() {
                return false;
            }
            let offset = lba as usize * self.geometry.sector_size as usize;
            let end = offset + self.geometry.sector_size as usize;
            if end > self.data.len() {
                return false;
            }
            self.data[offset..end].fill(0xE5);
        }
        true
    }

    /// Serializes the image to bytes by emitting the preserved header
    /// followed by the in-memory sector data.
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(self.header_bytes.len() + self.data.len());
        out.extend_from_slice(&self.header_bytes);
        out.extend_from_slice(&self.data);
        out
    }
}

/// Synthesizes a default header for the given format and geometry, matching
/// what the format-specific parsers would have produced for a freshly-built
/// image.
fn synthesize_default_header(format: HddFormat, geometry: HddGeometry) -> Vec<u8> {
    match format {
        HddFormat::Nhd => nhd::synth_header(geometry),
        HddFormat::Hdi => hdi::synth_header(geometry),
        HddFormat::Thd => thd::synth_header(geometry),
        HddFormat::Raw | HddFormat::AtFlat => Vec::new(),
    }
}

impl HddFormat {
    /// Returns the canonical file extension for this image format. Used when a
    /// programmatically built image is re-parsed by [`load_hdd_image`].
    pub fn file_extension(self) -> &'static str {
        match self {
            HddFormat::Nhd => "nhd",
            HddFormat::Hdi => "hdi",
            HddFormat::Thd => "thd",
            HddFormat::Raw => "h0",
            HddFormat::AtFlat => "hdd",
        }
    }
}

pub(crate) fn validate_geometry(
    cylinders: u32,
    heads: u32,
    sectors_per_track: u32,
    sector_size: u16,
) -> Result<(), HddError> {
    if cylinders == 0 {
        return Err(HddError::InvalidGeometry {
            field: "cylinders",
            value: cylinders,
        });
    }
    if heads == 0 {
        return Err(HddError::InvalidGeometry {
            field: "heads",
            value: heads,
        });
    }
    if sectors_per_track == 0 {
        return Err(HddError::InvalidGeometry {
            field: "sectors_per_track",
            value: sectors_per_track,
        });
    }
    if sector_size == 0 || !sector_size.is_power_of_two() {
        return Err(HddError::InvalidGeometry {
            field: "sector_size",
            value: sector_size as u32,
        });
    }
    Ok(())
}

pub fn load_hdd_image(extension: Option<&str>, data: &[u8]) -> Result<HddImage, HddError> {
    if data.len() >= 15 && &data[..15] == nhd::NHD_SIGNATURE {
        return HddImage::from_nhd(data);
    }
    let extension = extension.map(str::to_ascii_lowercase);
    match extension.as_deref() {
        Some("nhd") => HddImage::from_nhd(data),
        Some("hdi") => HddImage::from_hdi(data),
        Some("thd") => HddImage::from_thd(data),
        Some("h0" | "h1" | "h2" | "h3" | "h4") => HddImage::from_raw_flat(data.to_vec()),
        Some("hdd") => HddImage::from_at_flat(data.to_vec()),
        _ => Err(HddError::UnrecognizedFormat),
    }
}
