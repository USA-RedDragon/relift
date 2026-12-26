//! `CODE` resources: the jump table and A5 world of `CODE 0` and the segment
//! headers of `CODE n`, near model and the 32-bit far model.

use crate::error::{Error, Result};
use crate::util::{be16, be32};

/// `move.w #seg,-(sp)`, the second word of an unloaded jump table entry.
pub const MOVE_W_IMM_SP: u16 = 0x3F3C;
/// `_LoadSeg`, the last word of an unloaded jump table entry.
pub const LOAD_SEG: u16 = 0xA9F0;
/// `jmp abs.l`, the second word of a loaded jump table entry.
pub const JMP_ABS_L: u16 = 0x4EF9;
/// The marker of the far model: the first word of its jump table and of
/// each far segment header.
pub const FAR_MARKER: u16 = 0xFFFF;

/// One 8-byte jump table entry.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Entry {
    /// `offset, move.w #segment,-(sp), _LoadSeg`: the segment is not loaded.
    Unloaded {
        /// The offset of the routine in its segment, counted from the segment's first byte.
        offset: u16,
        /// The segment number.
        segment: u16,
    },
    /// `segment, jmp address`: the segment is loaded.
    Loaded {
        /// The segment number.
        segment: u16,
        /// The absolute address of the routine.
        address: u32,
    },
    /// Eight bytes that match neither form.
    Raw([u8; 8]),
}

/// `CODE 0`: the sizes of the A5 world and the jump table.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct JumpTable {
    /// The bytes of the A5 world above A5 (parameters and jump table).
    pub above_a5: u32,
    /// The bytes below A5 (the application's globals).
    pub below_a5: u32,
    /// The size of the jump table in bytes.
    pub table_size: u32,
    /// The offset of the jump table from A5, normally 32.
    pub table_offset: u32,
    /// Whether the table is a far model table (first word `0xFFFF`).
    pub far: bool,
    /// The decoded entries.
    pub entries: Vec<Entry>,
}

impl JumpTable {
    /// Parse the data of `CODE 0`.
    ///
    /// # Errors
    ///
    /// The data is shorter than its header or than the table size it states.
    pub fn parse(data: &[u8]) -> Result<Self> {
        let above_a5 = be32(data, 0, "CODE 0 header")?;
        let below_a5 = be32(data, 4, "CODE 0 header")?;
        let table_size = be32(data, 8, "CODE 0 header")?;
        let table_offset = be32(data, 12, "CODE 0 header")?;
        let body = data
            .get(16..)
            .ok_or(Error::Truncated("CODE 0 jump table"))?;
        let size = table_size as usize;
        if size > body.len() {
            return Err(Error::Truncated("CODE 0 jump table"));
        }
        let far = body.len() >= 2 && be16(body, 0, "CODE 0")? == FAR_MARKER && size >= 8;
        let skip = if far { 8 } else { 0 };
        let mut entries = Vec::new();
        let (chunks, _) = body[skip.min(size)..size].as_chunks::<8>();
        for raw in chunks {
            entries.push(decode_entry(*raw));
        }
        Ok(JumpTable {
            above_a5,
            below_a5,
            table_size,
            table_offset,
            far,
            entries,
        })
    }

    /// The segment numbers the table refers to, sorted, without repeats.
    pub fn segments(&self) -> Vec<u16> {
        let mut v: Vec<u16> = self
            .entries
            .iter()
            .filter_map(|e| match e {
                Entry::Unloaded { segment, .. } | Entry::Loaded { segment, .. } => Some(*segment),
                Entry::Raw(_) => None,
            })
            .collect();
        v.sort_unstable();
        v.dedup();
        v
    }
}

fn decode_entry(raw: [u8; 8]) -> Entry {
    let w = |i: usize| u16::from_be_bytes([raw[i], raw[i + 1]]);
    if w(2) == MOVE_W_IMM_SP && w(6) == LOAD_SEG {
        Entry::Unloaded {
            offset: w(0),
            segment: w(4),
        }
    } else if w(2) == JMP_ABS_L {
        Entry::Loaded {
            segment: w(0),
            address: u32::from_be_bytes([raw[4], raw[5], raw[6], raw[7]]),
        }
    } else {
        Entry::Raw(raw)
    }
}

/// The header of a `CODE n` segment.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Header {
    /// The 4-byte near model header.
    Near {
        /// The offset of the segment's first entry in the jump table.
        first_entry_offset: u16,
        /// The number of jump table entries the segment owns.
        entry_count: u16,
    },
    /// The 0x28-byte far model header; offsets are as the file stores them.
    Far {
        /// The offset from A5 of the first near model jump table entry.
        near_first: u32,
        /// The number of near model entries.
        near_count: u32,
        /// The offset from A5 of the first far model jump table entry.
        far_first: u32,
        /// The number of far model entries.
        far_count: u32,
        /// The offset in the segment of the A5 relocation information.
        a5_reloc_offset: u32,
        /// The A5 value the segment was linked against.
        a5_value: u32,
        /// The offset in the segment of the segment relocation information.
        seg_reloc_offset: u32,
        /// The load address the segment was linked against.
        load_address: u32,
    },
}

/// A parsed `CODE n` segment.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Segment<'a> {
    /// The segment's header.
    pub header: Header,
    /// The code after the header (the relocation tables of a far segment are inside it).
    pub code: &'a [u8],
}

/// The size of the far model segment header.
pub const FAR_HEADER_LEN: usize = 0x28;

impl<'a> Segment<'a> {
    /// Parse the data of `CODE n` for n of 1 or more.
    ///
    /// # Errors
    ///
    /// The data is shorter than its header.
    pub fn parse(data: &'a [u8]) -> Result<Self> {
        if be16(data, 0, "CODE header")? == FAR_MARKER {
            if data.len() < FAR_HEADER_LEN {
                return Err(Error::Truncated("far CODE header"));
            }
            let l = |o| be32(data, o, "far CODE header");
            let header = Header::Far {
                near_first: l(4)?,
                near_count: l(8)?,
                far_first: l(0xC)?,
                far_count: l(0x10)?,
                a5_reloc_offset: l(0x14)?,
                a5_value: l(0x18)?,
                seg_reloc_offset: l(0x1C)?,
                load_address: l(0x20)?,
            };
            Ok(Segment {
                header,
                code: &data[FAR_HEADER_LEN..],
            })
        } else {
            let header = Header::Near {
                first_entry_offset: be16(data, 0, "CODE header")?,
                entry_count: be16(data, 2, "CODE header")?,
            };
            Ok(Segment {
                header,
                code: &data[4..],
            })
        }
    }

    /// Whether the segment uses the far model.
    pub fn is_far(&self) -> bool {
        matches!(self.header, Header::Far { .. })
    }
}
