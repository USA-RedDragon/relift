//! Hard disk images: an HDF holding a whole drive with a Rigid Disk Block
//! (`RDSK` in one of the first 16 blocks, a `PART` chain with each
//! partition's DOS environment), or a bare partition image whose block 0
//! is a filesystem's (`DOS`). Source: the ROM Kernel Reference Manual,
//! Devices, the Rigid Disk Block appendix.

use std::collections::BTreeSet;

use crate::be::{bstr, get_u32, sum_skipping, u32_at};
use crate::bootblock::DosType;
use crate::error::{Error, Result};
use crate::fs::latin1;

/// The blocks searched for `RDSK`.
pub const RDB_LOCATION_LIMIT: usize = 16;
/// `RDSK`.
pub const ID_RDSK: u32 = 0x5244_534B;
/// `PART`.
pub const ID_PART: u32 = 0x5041_5254;
/// The end of a block chain.
pub const END: u32 = 0xFFFF_FFFF;

/// One partition.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Partition {
    /// The device name (`DH0`).
    pub name: String,
    /// The first block of the partition, in 512-byte drive blocks.
    pub start: u64,
    /// The partition's length in drive blocks.
    pub blocks: u64,
    /// The filesystem's block size in bytes.
    pub block_bytes: u32,
    /// The DOS type longword.
    pub dos_type: u32,
    /// The boot priority.
    pub boot_pri: i32,
    /// Whether the partition is bootable.
    pub bootable: bool,
    /// The reserved blocks at the start.
    pub reserved: u32,
}

impl Partition {
    /// The DOS type as `DOSn` when it is one.
    #[must_use]
    pub fn dos(&self) -> Option<DosType> {
        DosType::from_longword(self.dos_type)
    }
}

/// A hard disk image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HardDisk {
    /// Where the RDB was, or `None` for a bare partition image.
    pub rdb_block: Option<u32>,
    /// The drive block size.
    pub block_bytes: u32,
    /// Cylinders, heads and sectors per track from the RDB (0 for a bare
    /// image).
    pub geometry: (u32, u32, u32),
    /// The partitions.
    pub partitions: Vec<Partition>,
}

fn checked(b: &[u8], what: &str, n: u64) -> Result<()> {
    let longs = u32_at(b, 4) as usize;
    if longs < 2 || longs * 4 > b.len() {
        return Err(Error::Malformed(format!(
            "{what} at block {n} sums {longs} longwords"
        )));
    }
    if sum_skipping(&b[..longs * 4], usize::MAX) != 0 {
        return Err(Error::Malformed(format!(
            "{what} at block {n} has a bad checksum"
        )));
    }
    Ok(())
}

impl HardDisk {
    /// Read the partition layout of `data`.
    pub fn parse(data: &[u8]) -> Result<HardDisk> {
        if data.is_empty() {
            return Err(Error::Empty);
        }
        let rdb = (0..RDB_LOCATION_LIMIT)
            .find(|&n| get_u32(data, n * 512) == Some(ID_RDSK))
            .map(|n| n as u32);
        let Some(rdb_block) = rdb else {
            if DosType::from_longword(get_u32(data, 0).unwrap_or(0)).is_some() {
                let blocks = (data.len() / 512) as u64;
                return Ok(HardDisk {
                    rdb_block: None,
                    block_bytes: 512,
                    geometry: (0, 0, 0),
                    partitions: vec![Partition {
                        name: "DH0".into(),
                        start: 0,
                        blocks,
                        block_bytes: 512,
                        dos_type: u32_at(data, 0),
                        boot_pri: 0,
                        bootable: true,
                        reserved: 2,
                    }],
                });
            }
            return Err(Error::NotThisFormat(
                "no RDSK in the first 16 blocks and no DOS at block 0",
            ));
        };
        let at = rdb_block as usize * 512;
        let r = data.get(at..at + 512).ok_or(Error::Empty)?;
        checked(r, "the RDB", u64::from(rdb_block))?;
        let block_bytes = u32_at(r, 16);
        if block_bytes != 512 {
            return Err(Error::Unsupported(format!(
                "drive blocks of {block_bytes} bytes"
            )));
        }
        let geometry = (u32_at(r, 64), u32_at(r, 72), u32_at(r, 68));
        let mut partitions = Vec::new();
        let mut next = u32_at(r, 28);
        let mut seen = BTreeSet::new();
        while next != END && next != 0 {
            if !seen.insert(next) {
                return Err(Error::Malformed("the partition chain loops".into()));
            }
            let at = next as usize * 512;
            let p = data
                .get(at..at + 512)
                .ok_or(Error::BlockOutOfRange(u64::from(next)))?;
            if u32_at(p, 0) != ID_PART {
                return Err(Error::Malformed(format!(
                    "block {next} is not a PART block"
                )));
            }
            checked(p, "a PART block", u64::from(next))?;
            let env = |i: usize| u32_at(p, 128 + i * 4);
            let size_block = env(1) * 4;
            let surfaces = u64::from(env(3));
            let spb = u64::from(env(4).max(1));
            let bpt = u64::from(env(5));
            let low = u64::from(env(9));
            let high = u64::from(env(10));
            let per_cyl = surfaces * bpt * u64::from(size_block) / 512;
            let block_bytes = size_block * spb as u32;
            partitions.push(Partition {
                name: latin1(&bstr(p, 36, 31)),
                start: low * per_cyl,
                blocks: (high + 1 - low.min(high + 1)) * per_cyl,
                block_bytes,
                dos_type: if env(0) >= 16 { env(16) } else { 0x444F_5300 },
                boot_pri: if env(0) >= 15 { env(15) as i32 } else { 0 },
                bootable: u32_at(p, 20) & 1 != 0,
                reserved: env(6),
            });
            next = u32_at(p, 16);
        }
        Ok(HardDisk {
            rdb_block: Some(rdb_block),
            block_bytes,
            geometry,
            partitions,
        })
    }

    /// The bytes of partition `i` within `data`.
    pub fn partition_bytes<'a>(&self, data: &'a [u8], i: usize) -> Result<&'a [u8]> {
        let p = self
            .partitions
            .get(i)
            .ok_or_else(|| Error::NotFound(format!("partition {i}")))?;
        let s = p.start as usize * 512;
        let e = s + p.blocks as usize * 512;
        data.get(s..e).ok_or_else(|| {
            Error::Malformed(format!(
                "partition {} runs past the end of the image",
                p.name
            ))
        })
    }
}
