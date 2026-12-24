//! What discovery found.

use std::collections::{BTreeMap, BTreeSet};

/// Where an instruction's bytes come from.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum CodeSrc {
    /// The cartridge at the instruction's address.
    Rom,
    /// Work RAM holding these bytes (the instruction's own).
    Ram {
        /// The bytes.
        bytes: Vec<u8>,
    },
}

/// An instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The CPU address.
    pub addr: u32,
    /// Its bytes.
    pub src: CodeSrc,
}

impl Loc {
    /// A cartridge instruction at `addr`.
    #[must_use]
    pub fn rom(addr: u32) -> Loc {
        Loc {
            addr,
            src: CodeSrc::Rom,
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
    /// Code in work RAM whose bytes are not known.
    RamUnknown,
    /// A transfer to a device or unmapped address.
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
    /// Computed transfers known only to go somewhere in the BIOS area.
    pub bios_unknown: u64,
}

/// Discovery's result.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Every instruction found, with its length.
    pub instructions: BTreeMap<Loc, u8>,
    /// The entry points: roots, call targets and computed targets.
    pub entries: BTreeSet<u32>,
    /// The addresses in the BIOS area code transfers to (the runtime's C).
    pub bios_exits: BTreeSet<u32>,
    /// The handlers stored to each user interrupt vector.
    pub vectors: BTreeMap<u32, BTreeSet<u32>>,
    /// Transfers and fetches with no known code.
    pub unresolved: BTreeMap<Loc, BTreeSet<UnresolvedKind>>,
    /// The first instruction seen to transfer to each instruction.
    pub preds: BTreeMap<u32, u32>,
    /// The register values seen at [`crate::Config::watch`], as text.
    pub watched: Vec<String>,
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
}
