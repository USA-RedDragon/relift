//! What discovery found.

use std::collections::{BTreeMap, BTreeSet};

use crate::image::linear;

/// Where an instruction's bytes come from.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum CodeSrc {
    /// The cartridge image at this offset (the bank is the offset's top
    /// bits: `offset >> 16`).
    Rom {
        /// The image offset of the instruction's first byte.
        offset: u32,
    },
    /// Internal RAM holding these bytes (the instruction's own).
    Iram {
        /// The bytes.
        bytes: Vec<u8>,
    },
    /// No code is known there: the site of a fetch that failed.
    None,
}

/// An instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The block address: `CS << 16 | IP`.
    pub pc: u32,
    /// Its bytes.
    pub src: CodeSrc,
}

impl Loc {
    /// The cartridge instruction at `pc` read from image offset `offset`.
    #[must_use]
    pub fn rom(pc: u32, offset: u32) -> Loc {
        Loc {
            pc,
            src: CodeSrc::Rom { offset },
        }
    }

    /// The code segment.
    #[must_use]
    pub fn cs(&self) -> u16 {
        (self.pc >> 16) as u16
    }

    /// The instruction pointer.
    #[must_use]
    pub fn ip(&self) -> u16 {
        self.pc as u16
    }

    /// The 20-bit address.
    #[must_use]
    pub fn linear(&self) -> u32 {
        linear(u64::from(self.pc))
    }

    /// The 64 KiB bank of the image the bytes come from, for cartridge code.
    #[must_use]
    pub fn bank(&self) -> Option<u16> {
        match self.src {
            CodeSrc::Rom { offset } => Some((offset >> 16) as u16),
            _ => None,
        }
    }
}

/// Why a transfer or fetch has no known code.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnresolvedKind {
    /// A computed jump with no known target.
    Jump,
    /// A computed call with no known target.
    Call,
    /// A return whose address is not known.
    Return,
    /// An interrupt whose vector holds no known handler.
    Vector,
    /// Code in a ROM window whose bank register is not known.
    Bank,
    /// Code in internal RAM whose bytes are not known.
    IramUnknown,
    /// A transfer to SRAM, unpopulated RAM or ROM padding.
    Unmapped,
    /// Bytes that do not lift.
    Lift,
}

/// Counts of the work done.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Instructions evaluated.
    pub steps: u64,
    /// Paths run.
    pub runs: u64,
    /// States kept.
    pub keys: usize,
    /// The budget ran out.
    pub truncated: bool,
    /// Conditional branches split by the bounds of their compare.
    pub bounded: u64,
}

/// Discovery's result.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Every instruction found, with its length (one instruction is one
    /// block of the lifter).
    pub instructions: BTreeMap<Loc, u8>,
    /// The functions: the roots, call targets and computed targets found
    /// as instructions.
    pub functions: BTreeSet<Loc>,
    /// The block addresses transfers enter as functions.
    pub entries: BTreeSet<u32>,
    /// The handlers stored to each vector table slot (by its address).
    pub vectors: BTreeMap<u32, BTreeSet<u32>>,
    /// The values written to the hardware interrupt base (port 0xB0).
    pub vector_base: BTreeSet<u8>,
    /// The constant values written to each bank register.
    pub bank_writes: BTreeMap<u8, BTreeSet<u8>>,
    /// Transfers and fetches with no known code: the stop report.
    pub unresolved: BTreeMap<Loc, BTreeSet<UnresolvedKind>>,
    /// The first instruction seen to transfer to each block address.
    pub preds: BTreeMap<u32, u32>,
    /// Counts.
    pub stats: Stats,
}

impl Report {
    /// The unresolved sites in `kinds`.
    #[must_use]
    pub fn count(&self, kinds: &[UnresolvedKind]) -> usize {
        self.unresolved
            .values()
            .filter(|k| k.iter().any(|x| kinds.contains(x)))
            .count()
    }

    /// The instructions found at the block address `pc`.
    pub fn at(&self, pc: u32) -> impl Iterator<Item = &Loc> {
        self.instructions.keys().filter(move |l| l.pc == pc)
    }
}
