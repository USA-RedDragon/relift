//! What discovery found.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_s1c88::{logical, physical};

/// Where an instruction's bytes come from.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum CodeSrc {
    /// The cartridge at the instruction's address.
    Rom,
    /// RAM holding these bytes (the instruction's own).
    Ram {
        /// The bytes.
        bytes: Vec<u8>,
    },
}

/// An instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The block address (24 bits, [`relift_cpu_s1c88::block_of`]).
    pub addr: u32,
    /// Its bytes.
    pub src: CodeSrc,
}

impl Loc {
    /// A cartridge instruction at block address `addr`.
    #[must_use]
    pub fn rom(addr: u32) -> Loc {
        Loc {
            addr,
            src: CodeSrc::Rom,
        }
    }

    /// The physical address of the instruction's first byte.
    #[must_use]
    pub fn physical(&self) -> u32 {
        physical(u64::from(self.addr))
    }

    /// The code bank of the block (0 for the common area).
    #[must_use]
    pub fn bank(&self) -> u8 {
        logical(u64::from(self.addr)).1
    }
}

/// Why a transfer or fetch has no known code.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnresolvedKind {
    /// A computed jump with no known target.
    Jump,
    /// A computed call with no known target.
    Call,
    /// A transfer into the bank area whose offset is known but whose bank
    /// (NB or CB) is not.
    Bank,
    /// A return whose address is not known.
    Return,
    /// Code in RAM whose bytes are not known.
    RamUnknown,
    /// A transfer to an I/O register or open bus.
    Unmapped,
    /// Bytes that do not lift.
    Lift,
}

impl UnresolvedKind {
    /// The reason in words.
    #[must_use]
    pub fn reason(self) -> &'static str {
        match self {
            UnresolvedKind::Jump => "computed jump with no known target",
            UnresolvedKind::Call => "computed call with no known target",
            UnresolvedKind::Bank => "transfer into the bank area with an unknown bank",
            UnresolvedKind::Return => "return with no known address",
            UnresolvedKind::RamUnknown => "code in RAM whose bytes are not known",
            UnresolvedKind::Unmapped => "transfer to I/O or open bus",
            UnresolvedKind::Lift => "bytes that do not lift",
        }
    }
}

/// Why discovery stopped before reaching a fixed point.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Truncation {
    /// The shared walk reached its step budget with work pending.
    StepBudget,
    /// The last allowed round still had new facts to process.
    RoundLimit,
}

/// Counts of the work done.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Abstract block runs of the last round.
    pub steps: u64,
    /// Discovery stopped with work remaining.
    pub truncated: bool,
    /// Which limit prevented completion.
    pub truncation: Option<Truncation>,
    /// Compare sites where a finite index bound was applied.
    pub bounded: usize,
    /// Rounds of table bounding and RAM code.
    pub rounds: u32,
}

/// Discovery's result.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Every instruction found, with its length.
    pub instructions: BTreeMap<Loc, u8>,
    /// The entry points: roots, call targets and computed targets (block
    /// addresses).
    pub entries: BTreeSet<u32>,
    /// The vector slots seeded: slot number and its address.
    pub slots: BTreeMap<usize, u32>,
    /// The known BIOS addresses code transfers to (the runtime's HLE).
    pub bios_exits: BTreeSet<u32>,
    /// The instructions that transfer into the BIOS: the HLE boundaries.
    pub bios_calls: BTreeSet<u32>,
    /// Transfers and fetches with no known code.
    pub unresolved: BTreeMap<Loc, BTreeSet<UnresolvedKind>>,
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

    /// The blocks found as (physical address, bank), the bank 0 for the
    /// common area.
    #[must_use]
    pub fn blocks(&self) -> BTreeSet<(u32, u8)> {
        self.instructions
            .keys()
            .map(|l| (l.physical(), l.bank()))
            .collect()
    }

    /// Whether the cartridge instruction at block address `addr` was found.
    #[must_use]
    pub fn found(&self, addr: u32) -> bool {
        self.instructions.contains_key(&Loc::rom(addr))
    }

    /// Any truncation reason, then the misses with their address, bank,
    /// bytes and reason. Empty only after discovery completes without misses.
    #[must_use]
    pub fn stop_report(&self) -> String {
        let mut out = match self.stats.truncation {
            Some(Truncation::StepBudget) => {
                String::from("discovery truncated: step budget exhausted\n")
            }
            Some(Truncation::RoundLimit) => {
                String::from("discovery truncated: round limit reached before convergence\n")
            }
            None => String::new(),
        };
        for (l, kinds) in &self.unresolved {
            for k in kinds {
                let src = match &l.src {
                    CodeSrc::Rom => "rom".to_string(),
                    CodeSrc::Ram { bytes } => format!("ram {bytes:02x?}"),
                };
                let _ = writeln!(
                    out,
                    "miss {:06x} phys {:06x} bank {:02x} {src} {k:?}: {}",
                    l.addr,
                    l.physical(),
                    l.bank(),
                    k.reason()
                );
            }
        }
        out
    }
}
