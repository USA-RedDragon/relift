//! Segment relocation records and the chains of non-additive ones.

use crate::error::{Error, Result};
use crate::le16;

/// Bytes of one relocation record.
pub const RELOC_LEN: usize = 8;

/// The size and form of the location a record patches.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// 0: the low byte of the offset.
    LoByte,
    /// 2: a 16-bit selector (segment).
    Segment,
    /// 3: a 32-bit far pointer (offset then selector).
    FarAddr,
    /// 5: a 16-bit offset.
    Offset,
    /// 11: a 48-bit pointer (32-bit offset then selector).
    Ptr48,
    /// 13: a 32-bit offset.
    Offset32,
}

impl Source {
    fn from_byte(b: u8) -> Option<Source> {
        Some(match b {
            0 => Source::LoByte,
            2 => Source::Segment,
            3 => Source::FarAddr,
            5 => Source::Offset,
            11 => Source::Ptr48,
            13 => Source::Offset32,
            _ => return None,
        })
    }

    /// The record's source byte.
    #[must_use]
    pub fn byte(self) -> u8 {
        match self {
            Source::LoByte => 0,
            Source::Segment => 2,
            Source::FarAddr => 3,
            Source::Offset => 5,
            Source::Ptr48 => 11,
            Source::Offset32 => 13,
        }
    }

    /// Bytes the patched location spans.
    #[must_use]
    pub fn width(self) -> usize {
        match self {
            Source::LoByte => 1,
            Source::Segment | Source::Offset => 2,
            Source::FarAddr | Source::Offset32 => 4,
            Source::Ptr48 => 6,
        }
    }
}

/// The floating-point emulator fixups a linker leaves for the loader: the
/// x87 escape bytes the program carries as `INT 34h`..`INT 3Dh` calls.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OsFixup {
    /// 1: `FIARQQ`/`FJARQQ`.
    Fiarqq,
    /// 2: `FISRQQ`/`FJSRQQ`.
    Fisrqq,
    /// 3: `FICRQQ`/`FJCRQQ`.
    Ficrqq,
    /// 4: `FIERQQ`.
    Fierqq,
    /// 5: `FIDRQQ`.
    Fidrqq,
    /// 6: `FIWRQQ`.
    Fiwrqq,
    /// Any other number.
    Other(u16),
}

impl OsFixup {
    fn from_u16(v: u16) -> OsFixup {
        match v {
            1 => OsFixup::Fiarqq,
            2 => OsFixup::Fisrqq,
            3 => OsFixup::Ficrqq,
            4 => OsFixup::Fierqq,
            5 => OsFixup::Fidrqq,
            6 => OsFixup::Fiwrqq,
            o => OsFixup::Other(o),
        }
    }

    /// The fixup number.
    #[must_use]
    pub fn number(self) -> u16 {
        match self {
            OsFixup::Fiarqq => 1,
            OsFixup::Fisrqq => 2,
            OsFixup::Ficrqq => 3,
            OsFixup::Fierqq => 4,
            OsFixup::Fidrqq => 5,
            OsFixup::Fiwrqq => 6,
            OsFixup::Other(o) => o,
        }
    }
}

/// What a record points the location at.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Target {
    /// A fixed segment of this module and an offset in it.
    Internal {
        /// The segment number, from 1.
        segment: u8,
        /// The offset.
        offset: u16,
    },
    /// A moveable entry of this module, by ordinal.
    Moveable {
        /// The entry table ordinal.
        ordinal: u16,
    },
    /// An export of another module, by ordinal.
    ImportOrdinal {
        /// The module reference index, from 1.
        module: u16,
        /// The export ordinal.
        ordinal: u16,
    },
    /// An export of another module, by name.
    ImportName {
        /// The module reference index, from 1.
        module: u16,
        /// The name's offset in the imported name table.
        name: u16,
    },
    /// A floating-point emulator fixup.
    Os(OsFixup),
}

/// One relocation record.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Reloc {
    /// The location's form.
    pub source: Source,
    /// Add to the location's value instead of following a chain.
    pub additive: bool,
    /// The first location in the segment.
    pub offset: u16,
    /// The target.
    pub target: Target,
}

const ADDITIVE: u8 = 0x04;
const TARGET_MASK: u8 = 0x03;

/// Read `count` records of segment `number` from `b`.
///
/// coverage: win16/formats reloc.count reloc.lobyte reloc.segment reloc.far-addr reloc.offset reloc.ptr48 reloc.offset32 reloc.internal reloc.moveable reloc.import-ordinal reloc.import-name reloc.os-fixup reloc.additive
pub fn parse(b: &[u8], count: usize, number: u16) -> Result<Vec<Reloc>> {
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let r = &b[i * RELOC_LEN..(i + 1) * RELOC_LEN];
        let source = Source::from_byte(r[0]).ok_or(Error::RelocSource {
            segment: number,
            source: r[0],
        })?;
        if r[1] & !(ADDITIVE | TARGET_MASK) != 0 {
            return Err(Error::RelocFlags {
                segment: number,
                flags: r[1],
            });
        }
        let a = le16(r, 4);
        let c = le16(r, 6);
        let target = match r[1] & TARGET_MASK {
            0 if r[4] == 0xff => Target::Moveable { ordinal: c },
            0 => Target::Internal {
                segment: r[4],
                offset: c,
            },
            1 => Target::ImportOrdinal {
                module: a,
                ordinal: c,
            },
            2 => Target::ImportName { module: a, name: c },
            _ => Target::Os(OsFixup::from_u16(a)),
        };
        out.push(Reloc {
            source,
            additive: r[1] & ADDITIVE != 0,
            offset: le16(r, 2),
            target,
        });
    }
    Ok(out)
}

/// The record's eight bytes.
#[must_use]
pub fn write(r: &Reloc) -> [u8; RELOC_LEN] {
    let mut o = [0u8; RELOC_LEN];
    o[0] = r.source.byte();
    let (kind, a, c) = match r.target {
        Target::Internal { segment, offset } => (0, u16::from(segment), offset),
        Target::Moveable { ordinal } => (0, 0x00ff, ordinal),
        Target::ImportOrdinal { module, ordinal } => (1, module, ordinal),
        Target::ImportName { module, name } => (2, module, name),
        Target::Os(f) => (3, f.number(), 0),
    };
    o[1] = kind | if r.additive { ADDITIVE } else { 0 };
    o[2..4].copy_from_slice(&r.offset.to_le_bytes());
    o[4..6].copy_from_slice(&a.to_le_bytes());
    o[6..8].copy_from_slice(&c.to_le_bytes());
    o
}

impl Reloc {
    /// Every location the record patches in `image`: the one offset of an
    /// additive record, or the chain of a non-additive one, where each
    /// location holds the offset of the next and 0xFFFF ends it.
    ///
    /// coverage: win16/formats reloc.chain
    pub fn locations(&self, image: &[u8]) -> Result<Vec<u16>> {
        if self.additive || self.source == Source::LoByte {
            return Ok(vec![self.offset]);
        }
        let mut out = Vec::new();
        let mut at = self.offset;
        loop {
            let i = usize::from(at);
            if i + 2 > image.len() || out.len() > image.len() / 2 || out.contains(&at) {
                return Err(Error::BadChain { at });
            }
            out.push(at);
            let next = le16(image, i);
            if next == 0xffff {
                return Ok(out);
            }
            at = next;
        }
    }
}
