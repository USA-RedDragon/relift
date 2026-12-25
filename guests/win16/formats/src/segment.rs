//! The segment table and each segment's data.

use crate::error::{Error, Result};
use crate::le16;
use crate::reloc::Reloc;

/// Bytes of one segment table entry.
pub const SEGMENT_ENTRY_LEN: usize = 8;

/// A segment's flags word.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SegmentFlags(pub u16);

impl SegmentFlags {
    /// Data segment (clear: code).
    pub const DATA: u16 = 0x0001;
    /// The file data is iterated records.
    pub const ITERATED: u16 = 0x0008;
    /// The segment may move in memory.
    pub const MOVEABLE: u16 = 0x0010;
    /// Shared by every instance (pure).
    pub const SHAREABLE: u16 = 0x0020;
    /// Loaded when the module loads.
    pub const PRELOAD: u16 = 0x0040;
    /// Execute-only (code) or read-only (data).
    pub const READ_ONLY: u16 = 0x0080;
    /// Relocation records follow the data.
    pub const RELOCS: u16 = 0x0100;
    /// Conforming code segment.
    pub const CONFORMING: u16 = 0x0200;
    /// Descriptor privilege level (bits 10 and 11).
    pub const PRIVILEGE: u16 = 0x0c00;
    /// May be discarded and reloaded.
    pub const DISCARDABLE: u16 = 0x1000;
    /// A 32-bit (USE32) segment.
    pub const USE32: u16 = 0x2000;
    /// Part of a huge (more than 64 KiB) object.
    pub const HUGE: u16 = 0x4000;

    /// Whether every bit of `mask` is set.
    #[must_use]
    pub fn has(self, mask: u16) -> bool {
        self.0 & mask == mask
    }

    /// Whether the segment holds code.
    #[must_use]
    pub fn is_code(self) -> bool {
        self.0 & Self::DATA == 0
    }

    /// The descriptor privilege level.
    #[must_use]
    pub fn privilege(self) -> u8 {
        ((self.0 & Self::PRIVILEGE) >> 10) as u8
    }
}

/// One segment: its table entry, its file data and its relocations.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    /// The data's file offset in sectors; 0 when the segment has no file data.
    pub sector: u16,
    /// Bytes of file data; 0 means 65536 when `sector` is not 0.
    pub length: u16,
    /// Flags.
    pub flags: SegmentFlags,
    /// Bytes to allocate; 0 means 65536.
    pub min_alloc: u16,
    /// The file data as stored (iterated records when `ITERATED` is set).
    pub data: Vec<u8>,
    /// The relocation records, in file order.
    pub relocs: Vec<Reloc>,
}

impl Segment {
    /// Bytes of file data.
    #[must_use]
    pub fn file_len(&self) -> usize {
        if self.sector == 0 {
            0
        } else if self.length == 0 {
            0x10000
        } else {
            usize::from(self.length)
        }
    }

    /// Bytes the segment occupies in memory.
    #[must_use]
    pub fn alloc_len(&self) -> usize {
        if self.min_alloc == 0 {
            0x10000
        } else {
            usize::from(self.min_alloc)
        }
    }

    /// The segment's memory image before relocation: the data, expanded
    /// when iterated, zero-filled to the allocation size (or the data's
    /// size when that is larger).
    ///
    /// coverage: win16/formats seg.iterated seg.min-alloc
    pub fn image(&self, number: u16) -> Result<Vec<u8>> {
        let mut out = if self.flags.has(SegmentFlags::ITERATED) {
            expand_iterated(&self.data, number)?
        } else {
            self.data.clone()
        };
        let want = self.alloc_len().max(out.len());
        out.resize(want, 0);
        Ok(out)
    }
}

/// Expand iterated data: records of a repeat count, a byte count and the
/// bytes, until the data ends or a record has a zero count.
pub fn expand_iterated(b: &[u8], number: u16) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    let mut at = 0;
    while at + 4 <= b.len() {
        let reps = usize::from(le16(b, at));
        let n = usize::from(le16(b, at + 2));
        if reps == 0 {
            break;
        }
        let body = b
            .get(at + 4..at + 4 + n)
            .ok_or(Error::BadIteration(number))?;
        for _ in 0..reps {
            out.extend_from_slice(body);
        }
        if out.len() > 0x10000 {
            return Err(Error::BadIteration(number));
        }
        at += 4 + n;
    }
    Ok(out)
}

/// The fields of one table entry.
///
/// coverage: win16/formats seg.sector seg.length seg.flags seg.min-alloc seg.data seg.moveable seg.shareable seg.preload seg.read-only seg.relocs seg.conforming seg.privilege seg.discardable seg.use32 seg.huge
pub(crate) fn entry(b: &[u8], at: usize) -> (u16, u16, SegmentFlags, u16) {
    (
        le16(b, at),
        le16(b, at + 2),
        SegmentFlags(le16(b, at + 4)),
        le16(b, at + 6),
    )
}
