//! The IP.BIN meta area: the first 0x8000 bytes of the boot track.

use crate::error::{Error, Result};

/// The bytes of the system area.
pub const SIZE: usize = 0x8000;
/// The hardware identifier at offset 0.
pub const HARDWARE_ID: &[u8; 16] = b"SEGA SEGAKATANA ";

/// The text fields of the meta area, trailing spaces removed.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct IpBin {
    /// The hardware identifier.
    pub hardware_id: String,
    /// The maker identifier.
    pub maker_id: String,
    /// The device information: CRC, disc type and disc number.
    pub device_info: String,
    /// The area symbols, one letter per region (`J`, `U`, `E`).
    pub area_symbols: String,
    /// The peripheral support flags as written.
    pub peripherals: String,
    /// The product number.
    pub product_number: String,
    /// The product version.
    pub version: String,
    /// The release date as `YYYYMMDD`.
    pub release_date: String,
    /// The boot file name.
    pub boot_file: String,
    /// The software company name.
    pub company: String,
    /// The software title.
    pub title: String,
}

fn field(b: &[u8], at: usize, len: usize) -> String {
    String::from_utf8_lossy(&b[at..at + len])
        .trim_end_matches([' ', '\0'])
        .to_string()
}

impl IpBin {
    /// Parses the meta area from at least its first 0x100 bytes.
    pub fn parse(bytes: &[u8]) -> Result<IpBin> {
        if bytes.len() < 0x100 || &bytes[..16] != HARDWARE_ID {
            return Err(Error::NotIpBin);
        }
        Ok(IpBin {
            hardware_id: field(bytes, 0, 16),
            maker_id: field(bytes, 0x10, 16),
            device_info: field(bytes, 0x20, 16),
            area_symbols: field(bytes, 0x30, 8),
            peripherals: field(bytes, 0x38, 8),
            product_number: field(bytes, 0x40, 10),
            version: field(bytes, 0x4A, 6),
            release_date: field(bytes, 0x50, 16),
            boot_file: field(bytes, 0x60, 16),
            company: field(bytes, 0x70, 16),
            title: field(bytes, 0x80, 128),
        })
    }

    /// Whether the device information names a GD-ROM.
    pub fn is_gd_rom(&self) -> bool {
        self.device_info
            .split_whitespace()
            .nth(1)
            .is_some_and(|d| d.starts_with("GD-ROM"))
    }
}
