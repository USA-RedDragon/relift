//! The entry table: the module's exported entry points by ordinal.

use crate::error::{Error, Result};
use crate::le16;

/// An entry's flag byte.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct EntryFlags(pub u8);

impl EntryFlags {
    /// Exported.
    pub const EXPORTED: u8 = 0x01;
    /// Uses the module's shared global data segment.
    pub const SHARED_DATA: u8 = 0x02;

    /// Whether the entry is exported.
    #[must_use]
    pub fn exported(self) -> bool {
        self.0 & Self::EXPORTED != 0
    }

    /// Whether the entry loads the shared data segment.
    #[must_use]
    pub fn shared_data(self) -> bool {
        self.0 & Self::SHARED_DATA != 0
    }

    /// Parameter words copied on a ring transition (bits 3 to 7).
    #[must_use]
    pub fn param_words(self) -> u8 {
        self.0 >> 3
    }
}

/// Where an entry lives.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EntryKind {
    /// In a fixed segment (bundle indicator 1 to 0xFD).
    Fixed {
        /// The segment number.
        segment: u8,
    },
    /// In a moveable segment, reached through an `INT 3Fh` thunk (0xFF).
    Moveable {
        /// The segment number.
        segment: u8,
    },
    /// A constant, not an address (0xFE).
    Constant,
}

/// One entry point.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The ordinal, from 1.
    pub ordinal: u16,
    /// The flags.
    pub flags: EntryFlags,
    /// Where it lives.
    pub kind: EntryKind,
    /// The offset in its segment, or the constant.
    pub offset: u16,
}

/// The ordinals and entries of a table: unused ordinals are skipped.
///
/// coverage: win16/formats entry.bundle entry.unused entry.fixed entry.moveable entry.constant entry.exported entry.shared-data entry.param-words
pub fn parse(b: &[u8]) -> Result<Vec<Entry>> {
    let mut out = Vec::new();
    let mut at = 0;
    let mut ordinal: u32 = 1;
    while at < b.len() {
        let count = b[at];
        if count == 0 {
            break;
        }
        let indicator = *b.get(at + 1).ok_or(Error::Truncated("entry table"))?;
        at += 2;
        if indicator == 0 {
            ordinal += u32::from(count);
            continue;
        }
        let len = if indicator == 0xff { 6 } else { 3 };
        for _ in 0..count {
            let e = b.get(at..at + len).ok_or(Error::Truncated("entry table"))?;
            if ordinal > 0xffff {
                return Err(Error::TooManyEntries);
            }
            let (kind, offset) = match indicator {
                0xff => {
                    if e[1] != 0xcd || e[2] != 0x3f {
                        return Err(Error::BadMoveableEntry(ordinal as u16));
                    }
                    (EntryKind::Moveable { segment: e[3] }, le16(e, 4))
                }
                0xfe => (EntryKind::Constant, le16(e, 1)),
                s => (EntryKind::Fixed { segment: s }, le16(e, 1)),
            };
            out.push(Entry {
                ordinal: ordinal as u16,
                flags: EntryFlags(e[0]),
                kind,
                offset,
            });
            ordinal += 1;
            at += len;
        }
    }
    Ok(out)
}

/// The table's bytes: consecutive entries of one kind share a bundle and
/// gaps become unused bundles. Entries must be sorted by ordinal.
#[must_use]
pub fn write(entries: &[Entry]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut next: u32 = 1;
    let mut i = 0;
    while i < entries.len() {
        let mut gap = u32::from(entries[i].ordinal) - next;
        while gap > 0 {
            let n = gap.min(255);
            out.extend_from_slice(&[n as u8, 0]);
            gap -= n;
        }
        let indicator = indicator(entries[i].kind);
        let mut j = i;
        while j < entries.len()
            && j - i < 255
            && indicator_of(&entries[j]) == indicator
            && u32::from(entries[j].ordinal) == u32::from(entries[i].ordinal) + (j - i) as u32
        {
            j += 1;
        }
        out.extend_from_slice(&[(j - i) as u8, indicator]);
        for e in &entries[i..j] {
            out.push(e.flags.0);
            match e.kind {
                EntryKind::Moveable { segment } => {
                    out.extend_from_slice(&[0xcd, 0x3f, segment]);
                }
                EntryKind::Fixed { .. } | EntryKind::Constant => {}
            }
            out.extend_from_slice(&e.offset.to_le_bytes());
        }
        next = u32::from(entries[j - 1].ordinal) + 1;
        i = j;
    }
    out.push(0);
    out
}

fn indicator(k: EntryKind) -> u8 {
    match k {
        EntryKind::Fixed { segment } => segment,
        EntryKind::Moveable { .. } => 0xff,
        EntryKind::Constant => 0xfe,
    }
}

fn indicator_of(e: &Entry) -> u8 {
    indicator(e.kind)
}
