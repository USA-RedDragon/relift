//! The boot sector: the BIOS parameter block TOS reads the disk layout from,
//! and the executable check (the big-endian word sum of the 512 bytes is
//! `$1234`).

use crate::error::{Result, le16, need};
use crate::sectors::Geometry;

/// The word sum that makes a boot sector executable.
pub const EXECUTABLE_SUM: u16 = 0x1234;

/// The BIOS parameter block of a boot sector.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Bpb {
    /// Bytes per logical sector.
    pub bytes_per_sector: u16,
    /// Logical sectors per cluster.
    pub sectors_per_cluster: u8,
    /// Reserved logical sectors before the first FAT, the boot sector included.
    pub reserved: u16,
    /// FAT copies.
    pub fats: u8,
    /// Root directory entries.
    pub root_entries: u16,
    /// Logical sectors on the disk.
    pub total_sectors: u16,
    /// The media byte.
    pub media: u8,
    /// Logical sectors per FAT.
    pub sectors_per_fat: u16,
    /// Physical sectors per track.
    pub sectors_per_track: u16,
    /// Sides.
    pub sides: u16,
    /// Hidden sectors.
    pub hidden: u16,
}

impl Bpb {
    /// Whether the fields describe a usable FAT12 floppy.
    #[must_use]
    pub fn plausible(&self) -> bool {
        self.bytes_per_sector >= 512
            && self.bytes_per_sector.is_multiple_of(512)
            && self.bytes_per_sector <= 8192
            && self.sectors_per_cluster.is_power_of_two()
            && self.reserved >= 1
            && (1..=2).contains(&self.fats)
            && self.root_entries > 0
            && self.total_sectors > 0
            && self.sectors_per_fat > 0
            && (1..=2).contains(&self.sides)
            && (8..=21).contains(&self.sectors_per_track)
    }

    /// The physical geometry the block claims, when the size is whole tracks.
    #[must_use]
    pub fn geometry(&self) -> Option<Geometry> {
        if !self.plausible() {
            return None;
        }
        let phys = u32::from(self.total_sectors) * u32::from(self.bytes_per_sector / 512);
        let per_track = u32::from(self.sectors_per_track) * u32::from(self.sides);
        if phys % per_track != 0 {
            return None;
        }
        let tracks = u8::try_from(phys / per_track).ok()?;
        Some(Geometry {
            tracks,
            sides: self.sides as u8,
            sectors: self.sectors_per_track as u8,
        })
    }
}

/// A parsed boot sector.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BootSector {
    /// The 24-bit serial number at bytes 8 to 10.
    pub serial: u32,
    /// The parameter block.
    pub bpb: Bpb,
    /// The big-endian word sum of the sector.
    pub checksum: u16,
    /// Whether TOS runs the sector: the sum is `$1234`.
    pub executable: bool,
    /// The target of the branch at byte 0 when the sector starts with `BRA.S`.
    pub branch: Option<u16>,
}

/// The big-endian word sum of a 512-byte sector.
#[must_use]
pub fn word_sum(sector: &[u8]) -> u16 {
    sector[..512].as_chunks::<2>().0.iter().fold(0u16, |a, w| {
        a.wrapping_add(u16::from_be_bytes([w[0], w[1]]))
    })
}

impl BootSector {
    /// Parse the first 512 bytes of `sector`.
    ///
    /// # Errors
    ///
    /// Fewer than 512 bytes.
    ///
    /// coverage: atarist/formats boot.bpb boot.executable
    pub fn parse(sector: &[u8]) -> Result<Self> {
        need("boot sector", sector, 512)?;
        let b = sector;
        let bpb = Bpb {
            bytes_per_sector: le16(b, 11),
            sectors_per_cluster: b[13],
            reserved: le16(b, 14),
            fats: b[16],
            root_entries: le16(b, 17),
            total_sectors: le16(b, 19),
            media: b[21],
            sectors_per_fat: le16(b, 22),
            sectors_per_track: le16(b, 24),
            sides: le16(b, 26),
            hidden: le16(b, 28),
        };
        let checksum = word_sum(b);
        let branch = (b[0] == 0x60).then(|| 2 + u16::from(b[1]));
        Ok(BootSector {
            serial: u32::from(b[8]) | u32::from(b[9]) << 8 | u32::from(b[10]) << 16,
            bpb,
            checksum,
            executable: checksum == EXECUTABLE_SUM,
            branch,
        })
    }
}

/// Set the last word of a 512-byte sector so the sector sums to `sum`.
pub fn seal(sector: &mut [u8], sum: u16) {
    sector[510] = 0;
    sector[511] = 0;
    let fix = sum.wrapping_sub(word_sum(sector));
    sector[510..512].copy_from_slice(&fix.to_be_bytes());
}
