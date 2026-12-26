//! Fork data records and extents: the 80-byte `HFSPlusForkData` of the
//! volume header and catalog file records, and the keys and records of the
//! extents overflow file that hold a fork's extents after its first eight.

use std::cmp::Ordering;

use crate::be;
use crate::error::{Error, Result};

/// The size of a fork data record.
pub const FORK_DATA_LEN: usize = 80;
/// The extents in a fork data record or an extents overflow record.
pub const EXTENTS_PER_RECORD: usize = 8;
/// The size of an extents overflow record.
pub const EXTENT_RECORD_LEN: usize = 64;
/// `keyLength` of an extents overflow key.
pub const EXTENT_KEY_LEN: u16 = 10;

/// One run of allocation blocks.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Extent {
    /// `startBlock`.
    pub start_block: u32,
    /// `blockCount`.
    pub block_count: u32,
}

/// Eight extents from `b` at `at`, stopping at the first empty one.
pub(crate) fn extents(b: &[u8], at: usize) -> Result<Vec<Extent>> {
    be::slice(b, at, EXTENT_RECORD_LEN, "extent record")?;
    let mut out = Vec::new();
    for i in 0..EXTENTS_PER_RECORD {
        let e = Extent {
            start_block: be::u32(b, at + i * 8, "startBlock")?,
            block_count: be::u32(b, at + i * 8 + 4, "blockCount")?,
        };
        if e.block_count == 0 {
            break;
        }
        out.push(e);
    }
    Ok(out)
}

/// A fork data record.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct ForkData {
    /// `logicalSize`: the fork's bytes.
    pub logical_size: u64,
    /// `clumpSize`.
    pub clump_size: u32,
    /// `totalBlocks`: allocation blocks in all of the fork's extents.
    pub total_blocks: u32,
    /// The record's extents, up to eight, without the empty ones.
    pub extents: Vec<Extent>,
}

impl ForkData {
    /// The fork data record at `at` of `b`.
    ///
    /// # Errors
    ///
    /// `b` is too short.
    pub fn parse(b: &[u8], at: usize) -> Result<ForkData> {
        be::slice(b, at, FORK_DATA_LEN, "fork data")?;
        let hi = be::u32(b, at, "logicalSize")?;
        let lo = be::u32(b, at + 4, "logicalSize")?;
        Ok(ForkData {
            logical_size: (u64::from(hi) << 32) | u64::from(lo),
            clump_size: be::u32(b, at + 8, "clumpSize")?,
            total_blocks: be::u32(b, at + 12, "totalBlocks")?,
            extents: extents(b, at + 16)?,
        })
    }

    /// The allocation blocks in this record's own extents.
    pub fn record_blocks(&self) -> u64 {
        self.extents.iter().map(|e| u64::from(e.block_count)).sum()
    }
}

/// Which fork of a file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ForkType {
    /// The data fork, `forkType` 0x00.
    Data,
    /// The resource fork, `forkType` 0xFF.
    Resource,
}

impl ForkType {
    /// The `forkType` byte.
    pub fn byte(self) -> u8 {
        match self {
            ForkType::Data => 0x00,
            ForkType::Resource => 0xFF,
        }
    }

    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            ForkType::Data => "data",
            ForkType::Resource => "resource",
        }
    }
}

/// The key of an extents overflow record.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ExtentKey {
    /// `forkType`.
    pub fork_type: u8,
    /// `fileID`.
    pub file_id: u32,
    /// `startBlock`: the fork's block number of the record's first extent.
    pub start_block: u32,
}

impl ExtentKey {
    /// Read a key from its bytes, `keyLength` included.
    ///
    /// # Errors
    ///
    /// The key is short or its `keyLength` is not 10.
    pub fn parse(k: &[u8]) -> Result<ExtentKey> {
        let len = be::u16(k, 0, "extent keyLength")?;
        if len != EXTENT_KEY_LEN {
            return Err(Error::Malformed(format!("extent keyLength {len}")));
        }
        Ok(ExtentKey {
            fork_type: be::slice(k, 2, 1, "forkType")?[0],
            file_id: be::u32(k, 4, "extent fileID")?,
            start_block: be::u32(k, 8, "extent startBlock")?,
        })
    }

    /// The order of the extents overflow file: `fileID`, then `forkType`,
    /// then `startBlock`.
    pub fn compare(&self, other: &ExtentKey) -> Ordering {
        (self.file_id, self.fork_type, self.start_block).cmp(&(
            other.file_id,
            other.fork_type,
            other.start_block,
        ))
    }
}
