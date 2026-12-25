//! The boot sector of a PC-98 floppy or partition: the IPL check and the
//! BIOS parameter block at offset 0x0B.

use crate::error::{Error, Result};

/// Offset of the IPL signature `IPL1` in a PC-98 boot sector.
pub const IPL_SIGNATURE_OFFSET: usize = 4;

/// The BIOS parameter block of a FAT volume.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Bpb {
    /// Bytes per logical sector: 256, 512, 1024 or 2048.
    pub bytes_per_sector: u16,
    /// Logical sectors per cluster, a power of two.
    pub sectors_per_cluster: u8,
    /// Reserved logical sectors before the first FAT.
    pub reserved_sectors: u16,
    /// Number of FAT copies.
    pub fats: u8,
    /// Root directory entries.
    pub root_entries: u16,
    /// Total logical sectors of the volume.
    pub total_sectors: u32,
    /// Media descriptor byte.
    pub media: u8,
    /// Logical sectors per FAT.
    pub sectors_per_fat: u16,
    /// Physical sectors per track, 0 when absent.
    pub sectors_per_track: u16,
    /// Heads, 0 when absent.
    pub heads: u16,
    /// Sectors before the volume, 0 when absent.
    pub hidden_sectors: u32,
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

impl Bpb {
    /// Reads the BPB at offset 0x0B of a boot sector and checks that the
    /// fields describe a FAT12 or FAT16 volume.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] under 0x24 bytes, [`Error::BadBpb`] when a field is
    /// out of range.
    pub fn parse(boot: &[u8]) -> Result<Self> {
        if boot.len() < 0x24 {
            return Err(Error::Truncated { what: "BPB" });
        }
        let bytes_per_sector = le16(boot, 0x0B);
        let sectors_per_cluster = boot[0x0D];
        let reserved_sectors = le16(boot, 0x0E);
        let fats = boot[0x10];
        let root_entries = le16(boot, 0x11);
        let total16 = le16(boot, 0x13);
        let media = boot[0x15];
        let sectors_per_fat = le16(boot, 0x16);
        let total32 = le32(boot, 0x20);
        if !matches!(bytes_per_sector, 256 | 512 | 1024 | 2048) {
            return Err(Error::BadBpb(
                "bytes per sector is not 256, 512, 1024 or 2048",
            ));
        }
        if sectors_per_cluster == 0 || !sectors_per_cluster.is_power_of_two() {
            return Err(Error::BadBpb("sectors per cluster is not a power of two"));
        }
        if reserved_sectors == 0 {
            return Err(Error::BadBpb("no reserved sector"));
        }
        if fats == 0 || fats > 4 {
            return Err(Error::BadBpb("FAT count is not 1 to 4"));
        }
        if root_entries == 0 {
            return Err(Error::BadBpb("no root directory entries"));
        }
        if media < 0xF0 {
            return Err(Error::BadBpb("media descriptor below 0xF0"));
        }
        if sectors_per_fat == 0 {
            return Err(Error::BadBpb("no sectors per FAT"));
        }
        let total_sectors = if total16 != 0 {
            u32::from(total16)
        } else {
            total32
        };
        if total_sectors == 0 {
            return Err(Error::BadBpb("no total sectors"));
        }
        Ok(Self {
            bytes_per_sector,
            sectors_per_cluster,
            reserved_sectors,
            fats,
            root_entries,
            total_sectors,
            media,
            sectors_per_fat,
            sectors_per_track: le16(boot, 0x18),
            heads: le16(boot, 0x1A),
            hidden_sectors: le32(boot, 0x1C),
        })
    }

    /// Bytes of one cluster.
    #[must_use]
    pub fn cluster_bytes(&self) -> u32 {
        u32::from(self.bytes_per_sector) * u32::from(self.sectors_per_cluster)
    }

    /// Logical sectors of the root directory.
    #[must_use]
    pub fn root_sectors(&self) -> u32 {
        (u32::from(self.root_entries) * 32).div_ceil(u32::from(self.bytes_per_sector))
    }

    /// First logical sector of the root directory.
    #[must_use]
    pub fn root_start(&self) -> u32 {
        u32::from(self.reserved_sectors) + u32::from(self.fats) * u32::from(self.sectors_per_fat)
    }

    /// First logical sector of the data area.
    #[must_use]
    pub fn data_start(&self) -> u32 {
        self.root_start() + self.root_sectors()
    }

    /// Number of data clusters, 0 when the layout leaves no room.
    #[must_use]
    pub fn clusters(&self) -> u32 {
        self.total_sectors.saturating_sub(self.data_start()) / u32::from(self.sectors_per_cluster)
    }
}

/// The parts of a boot sector the loaders look at.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BootSector {
    /// The first three bytes, a jump on a DOS boot sector.
    pub jump: [u8; 3],
    /// Whether bytes 4 to 7 read `IPL1`.
    pub ipl1: bool,
    /// Whether the last two bytes of the sector are `55 AA`.
    pub signature_55aa: bool,
    /// The OEM name at offset 3 as 8 ASCII bytes with other bytes replaced by `.`.
    pub oem: String,
    /// The BPB when it is valid.
    pub bpb: Option<Bpb>,
}

impl BootSector {
    /// Reads a boot sector.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] under 32 bytes.
    pub fn parse(sector: &[u8]) -> Result<Self> {
        if sector.len() < 32 {
            return Err(Error::Truncated {
                what: "boot sector",
            });
        }
        let oem = sector[3..11]
            .iter()
            .map(|&b| {
                if (0x20..0x7F).contains(&b) {
                    char::from(b)
                } else {
                    '.'
                }
            })
            .collect();
        Ok(Self {
            jump: [sector[0], sector[1], sector[2]],
            ipl1: &sector[IPL_SIGNATURE_OFFSET..IPL_SIGNATURE_OFFSET + 4] == b"IPL1",
            signature_55aa: sector[sector.len() - 2..] == [0x55, 0xAA],
            oem,
            bpb: Bpb::parse(sector).ok(),
        })
    }
}
