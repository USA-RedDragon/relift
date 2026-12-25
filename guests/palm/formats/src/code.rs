//! The 68k code resources of an application: `code 0`, the A5 world sizes
//! and the jump table in the layout of the 68k Macintosh `CODE 0`, and
//! `pref 0`, the launch preferences. `code 1` and up are the segments; their
//! bytes are code and are not parsed here.

use crate::error::{Error, Result};
use crate::header::{be16, be32};

/// `move.w #imm,-(sp)`: pushes the segment number in an unloaded entry.
pub const MOVE_W_IMM_PUSH: u16 = 0x3F3C;
/// The `_LoadSeg` A-line trap of an unloaded entry.
pub const LOAD_SEG: u16 = 0xA9F0;
/// `jmp (abs).l`: the jump of a loaded entry.
pub const JMP_ABS_L: u16 = 0x4EF9;
/// Length of the `code 0` header.
pub const CODE0_HEADER_LEN: usize = 16;
/// Length of the short `code 0` some assemblers write: the two A5 sizes only.
pub const CODE0_SHORT_LEN: usize = 8;
/// Length of one jump table entry.
pub const JUMP_ENTRY_LEN: usize = 8;

/// One 8-byte jump table entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum JumpEntry {
    /// Not loaded: `offset`, `move.w #segment,-(sp)`, `_LoadSeg`. The routine
    /// is at `offset` into segment `segment` (past its 4-byte header on a
    /// Macintosh; Palm segments have none).
    Unloaded {
        /// The routine's offset in the segment.
        offset: u16,
        /// The segment, the id of a `code` resource.
        segment: u16,
    },
    /// Loaded: `segment`, `jmp target`.
    Loaded {
        /// The segment.
        segment: u16,
        /// The absolute address.
        target: u32,
    },
    /// Any other 8 bytes (a far-model or tool-specific entry), kept as is.
    Other([u8; 8]),
}

impl JumpEntry {
    fn parse(b: &[u8]) -> JumpEntry {
        let w = |i| be16(b, i);
        if w(2) == MOVE_W_IMM_PUSH && w(6) == LOAD_SEG {
            JumpEntry::Unloaded {
                offset: w(0),
                segment: w(4),
            }
        } else if w(2) == JMP_ABS_L {
            JumpEntry::Loaded {
                segment: w(0),
                target: be32(b, 4),
            }
        } else {
            let mut o = [0u8; 8];
            o.copy_from_slice(&b[..8]);
            JumpEntry::Other(o)
        }
    }

    /// The 8 bytes of the entry.
    #[must_use]
    pub fn to_bytes(self) -> [u8; 8] {
        let mut o = [0u8; 8];
        match self {
            JumpEntry::Unloaded { offset, segment } => {
                o[..2].copy_from_slice(&offset.to_be_bytes());
                o[2..4].copy_from_slice(&MOVE_W_IMM_PUSH.to_be_bytes());
                o[4..6].copy_from_slice(&segment.to_be_bytes());
                o[6..].copy_from_slice(&LOAD_SEG.to_be_bytes());
            }
            JumpEntry::Loaded { segment, target } => {
                o[..2].copy_from_slice(&segment.to_be_bytes());
                o[2..4].copy_from_slice(&JMP_ABS_L.to_be_bytes());
                o[4..].copy_from_slice(&target.to_be_bytes());
            }
            JumpEntry::Other(b) => o = b,
        }
        o
    }
}

/// The jump table of a full `code 0`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct JumpTable {
    /// The A5 offset of the table.
    pub a5_offset: u32,
    /// The entries; entry 0 is the start of the application.
    pub entries: Vec<JumpEntry>,
    /// Bytes after the table, kept as is.
    pub trailer: Vec<u8>,
}

/// The `code 0` resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Code0 {
    /// Bytes above A5: the application parameters and the jump table.
    pub above_a5: u32,
    /// Bytes below A5: the application globals.
    pub below_a5: u32,
    /// The jump table; `None` for the 8-byte short form.
    pub jump_table: Option<JumpTable>,
}

impl Code0 {
    /// Read a `code 0` resource.
    ///
    /// coverage: palm/formats code0.a5-sizes code0.jump-table code0.entry.unloaded code0.entry.loaded
    ///
    /// # Errors
    ///
    /// The resource is shorter than 8 bytes, or than 16 when it is not the
    /// short form, or the jump table size is not a multiple of 8 or runs past
    /// the end.
    pub fn parse(b: &[u8]) -> Result<Code0> {
        if b.len() < CODE0_SHORT_LEN {
            return Err(Error::Truncated {
                resource: "code 0",
                field: "A5 sizes",
            });
        }
        let above_a5 = be32(b, 0);
        let below_a5 = be32(b, 4);
        if b.len() == CODE0_SHORT_LEN {
            return Ok(Code0 {
                above_a5,
                below_a5,
                jump_table: None,
            });
        }
        if b.len() < CODE0_HEADER_LEN {
            return Err(Error::Truncated {
                resource: "code 0",
                field: "jump table header",
            });
        }
        let size = be32(b, 8);
        let have = b.len() - CODE0_HEADER_LEN;
        if !(size as usize).is_multiple_of(JUMP_ENTRY_LEN) || size as usize > have {
            return Err(Error::JumpTable { size, have });
        }
        let end = CODE0_HEADER_LEN + size as usize;
        Ok(Code0 {
            above_a5,
            below_a5,
            jump_table: Some(JumpTable {
                a5_offset: be32(b, 12),
                entries: b[CODE0_HEADER_LEN..end]
                    .as_chunks::<JUMP_ENTRY_LEN>()
                    .0
                    .iter()
                    .map(|c| JumpEntry::parse(c))
                    .collect(),
                trailer: b[end..].to_vec(),
            }),
        })
    }

    /// The bytes of the resource.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut o = Vec::new();
        o.extend_from_slice(&self.above_a5.to_be_bytes());
        o.extend_from_slice(&self.below_a5.to_be_bytes());
        if let Some(t) = &self.jump_table {
            let size = (t.entries.len() * JUMP_ENTRY_LEN) as u32;
            o.extend_from_slice(&size.to_be_bytes());
            o.extend_from_slice(&t.a5_offset.to_be_bytes());
            for e in &t.entries {
                o.extend_from_slice(&e.to_bytes());
            }
            o.extend_from_slice(&t.trailer);
        }
        o
    }
}

/// The `pref` resource (`SysAppPrefsType`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Pref {
    /// The task priority.
    pub priority: u16,
    /// The stack size in bytes.
    pub stack_size: u32,
    /// The minimum free dynamic heap in bytes.
    pub minimum_heap: u32,
}

/// Length of the `pref` resource.
pub const PREF_LEN: usize = 10;

impl Pref {
    /// Read a `pref` resource.
    ///
    /// # Errors
    ///
    /// It is shorter than 10 bytes.
    pub fn parse(b: &[u8]) -> Result<Pref> {
        if b.len() < PREF_LEN {
            return Err(Error::Truncated {
                resource: "pref",
                field: "minHeapSpace",
            });
        }
        Ok(Pref {
            priority: be16(b, 0),
            stack_size: be32(b, 2),
            minimum_heap: be32(b, 6),
        })
    }

    /// The 10 bytes of the resource.
    #[must_use]
    pub fn to_bytes(self) -> Vec<u8> {
        let mut o = self.priority.to_be_bytes().to_vec();
        o.extend_from_slice(&self.stack_size.to_be_bytes());
        o.extend_from_slice(&self.minimum_heap.to_be_bytes());
        o
    }
}
