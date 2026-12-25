//! The PC-98 hard disk partition table: sector 1 of cylinder 0 holds 16
//! entries of 32 bytes.

use relift_diskimg::HddGeometry;

use crate::error::{Error, Result};
use crate::source::Source;

/// Entries in the table.
pub const ENTRIES: usize = 16;

/// Bytes of one entry.
pub const ENTRY_BYTES: usize = 32;

/// A cylinder, head and sector address as the table stores it: sector, head,
/// cylinder low, cylinder high.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Chs {
    /// Cylinder.
    pub cylinder: u16,
    /// Head.
    pub head: u8,
    /// Sector, from 0.
    pub sector: u8,
}

impl Chs {
    fn parse(b: &[u8]) -> Self {
        Self {
            sector: b[0],
            head: b[1],
            cylinder: u16::from_le_bytes([b[2], b[3]]),
        }
    }

    /// The logical block address on a disk of `geometry`, `None` when the
    /// address is outside the geometry.
    #[must_use]
    pub fn lba(self, geometry: &HddGeometry) -> Option<u32> {
        if self.cylinder >= geometry.cylinders
            || self.head >= geometry.heads
            || self.sector >= geometry.sectors_per_track
        {
            return None;
        }
        Some(
            (u32::from(self.cylinder) * u32::from(geometry.heads) + u32::from(self.head))
                * u32::from(geometry.sectors_per_track)
                + u32::from(self.sector),
        )
    }
}

/// One used entry of the partition table.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Partition {
    /// The slot, 0 to 15.
    pub index: usize,
    /// The first byte, the mid: bit 7 is the bootable flag.
    pub mid: u8,
    /// The second byte, the sid: bit 7 is the active flag, bits 0 to 6 the system id.
    pub sid: u8,
    /// Address of the IPL sector.
    pub ipl: Chs,
    /// Address of the first sector.
    pub start: Chs,
    /// Address of the last cylinder: sector and head of the end address.
    pub end: Chs,
    /// The name, 16 bytes with trailing spaces and NULs cut.
    pub name: String,
}

impl Partition {
    /// Whether the mid byte marks the partition bootable.
    #[must_use]
    pub fn bootable(&self) -> bool {
        self.mid & 0x80 != 0
    }

    /// Whether the sid byte marks the partition active.
    #[must_use]
    pub fn active(&self) -> bool {
        self.sid & 0x80 != 0
    }

    /// The system id, the sid without the active flag.
    #[must_use]
    pub fn system_id(&self) -> u8 {
        self.sid & 0x7F
    }

    /// A name for the system id.
    #[must_use]
    pub fn system(&self) -> &'static str {
        match self.system_id() {
            0x01 => "DOS FAT12",
            0x11 => "DOS FAT16",
            0x21 => "DOS FAT16 large",
            0x00 => "unused",
            _ => "other",
        }
    }

    /// First and last logical block of the partition on `geometry`.
    ///
    /// # Errors
    ///
    /// [`Error::BadPartition`] when an address is outside the geometry or the
    /// end is before the start.
    pub fn span(&self, geometry: &HddGeometry) -> Result<(u32, u32)> {
        let start = self
            .start
            .lba(geometry)
            .ok_or(Error::BadPartition("start is outside the disk"))?;
        let end_cyl = Chs {
            sector: geometry.sectors_per_track.saturating_sub(1),
            head: geometry.heads.saturating_sub(1),
            cylinder: self.end.cylinder,
        };
        let end = end_cyl
            .lba(geometry)
            .ok_or(Error::BadPartition("end is outside the disk"))?;
        if end < start {
            return Err(Error::BadPartition("end is before the start"));
        }
        Ok((start, end))
    }
}

/// The parsed table.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PartitionTable {
    /// The used entries in slot order.
    pub partitions: Vec<Partition>,
}

impl PartitionTable {
    /// Reads the 512 bytes at the start of physical sector 1.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] when the disk has no sector 1,
    /// [`Error::NoPartition`] when no entry is used.
    pub fn read(source: &dyn Source) -> Result<Self> {
        let at = source.sector_size() as u64;
        let bytes = source.bytes(at, ENTRIES * ENTRY_BYTES, "partition table")?;
        Self::parse(&bytes)
    }

    /// Parses 16 entries from `bytes`.
    ///
    /// # Errors
    ///
    /// [`Error::Truncated`] under 512 bytes, [`Error::NoPartition`] when no
    /// entry is used.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.len() < ENTRIES * ENTRY_BYTES {
            return Err(Error::Truncated {
                what: "partition table",
            });
        }
        let mut partitions = Vec::new();
        for (index, e) in bytes
            .as_chunks::<ENTRY_BYTES>()
            .0
            .iter()
            .take(ENTRIES)
            .enumerate()
        {
            if e[0] == 0 && e[1] == 0 {
                continue;
            }
            let name = String::from_utf8_lossy(&e[16..32])
                .chars()
                .map(|c| {
                    if c.is_ascii_graphic() || c == ' ' {
                        c
                    } else {
                        '.'
                    }
                })
                .collect::<String>()
                .trim_end_matches([' ', '.'])
                .to_owned();
            partitions.push(Partition {
                index,
                mid: e[0],
                sid: e[1],
                ipl: Chs::parse(&e[4..8]),
                start: Chs::parse(&e[8..12]),
                end: Chs::parse(&e[12..16]),
                name,
            });
        }
        if partitions.is_empty() {
            return Err(Error::NoPartition);
        }
        Ok(Self { partitions })
    }
}
