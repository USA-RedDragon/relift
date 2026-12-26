//! What discovery found.

use std::collections::{BTreeMap, BTreeSet};

use crate::machine::SourceId;

/// Where an instruction is: the CPU address and what the CPU fetches it
/// from (the source and the offset there).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The CPU address.
    pub addr: u16,
    /// The source.
    pub src: SourceId,
    /// The offset in the source.
    pub off: u32,
}

/// One form of an instruction found in RAM.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RamForm {
    /// Its bytes as found.
    pub raw: Vec<u8>,
    /// The bytes that must match ([`relift_cpu_mos6502::matched_bytes`]):
    /// the opcode, and every byte of an instruction that keeps its
    /// operands as lifted (a control transfer); the others are read live.
    pub mask: Vec<bool>,
}

/// The 6502's rule for RAM code ([`relift_ramcode::MatchMask`]): the
/// opcode, plus the operands of an instruction lifted with them fixed.
#[derive(Clone, Debug)]
pub struct Mask6502(pub relift_cpu_mos6502::Options);

impl relift_ramcode::MatchMask for Mask6502 {
    fn mask(&self, _ctx: u16, addr: u64, bytes: &[u8]) -> Vec<bool> {
        let mut b = [0u8; 8];
        for (d, s) in b.iter_mut().zip(bytes) {
            *d = *s;
        }
        relift_cpu_mos6502::matched_bytes(&b, addr as u16, &self.0)
            .map(|m| {
                (0..bytes.len())
                    .map(|i| m.get(i).copied().unwrap_or(true))
                    .collect()
            })
            .unwrap_or_else(|_| vec![true; bytes.len()])
    }
}

/// Why a transfer or an instruction is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed jump whose target is not known.
    Computed,
    /// A return to an address the code pushed and that is not known.
    ComputedReturn,
    /// An indirect jump through a RAM vector no store gave a value.
    RamVector(u16),
    /// A target with no bytes known at build time (RAM nothing put code
    /// in, a hardware register, nothing mapped).
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// RAM code whose matched bytes a store with a value discovery knows
    /// changes to a byte no lifted form has (a store of a value it does not
    /// know is left to the run-time check, which stops at a version that
    /// was not lifted).
    SelfModifying,
    /// An access switched the control state with data not known.
    Banking,
}

impl Miss {
    /// A short name for reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Miss::Computed => "computed-jump",
            Miss::ComputedReturn => "computed-return",
            Miss::RamVector(_) => "ram-vector",
            Miss::NoCode(_) => "no-code",
            Miss::Unlifted => "unlifted",
            Miss::SelfModifying => "self-modifying",
            Miss::Banking => "banking",
        }
    }
}

/// Candidate code found by discovery. Empty `unresolved` means that the walk
/// recorded no misses, not that all runtime targets are known.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its length.
    pub code: BTreeMap<Loc, u8>,
    /// The forms of each instruction found in RAM, by matched bytes.
    pub ram: BTreeMap<Loc, BTreeMap<Vec<u8>, RamForm>>,
    /// What discovery could not follow, by the instruction.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The words stored to each RAM address pair, and those the caller gave.
    pub vectors: BTreeMap<u16, BTreeSet<u16>>,
    /// The instruction each target was first reached from.
    pub via: BTreeMap<u16, Loc>,
    /// Blocks run.
    pub steps: usize,
    /// Instructions the build-time concrete run ran.
    pub concrete_steps: u64,
    /// Discovery stopped at its step budget.
    pub truncated: bool,
}

impl Report {
    /// Instructions found in `src`.
    #[must_use]
    pub fn count(&self, src: SourceId) -> usize {
        self.code.keys().filter(|l| l.src == src).count()
    }

    /// Distinct bytes of `src` covered by the instructions found.
    #[must_use]
    pub fn bytes(&self, src: SourceId) -> usize {
        let mut b = BTreeSet::new();
        for (l, n) in &self.code {
            if l.src == src {
                for i in 0..u32::from(*n) {
                    b.insert(l.off + i);
                }
            }
        }
        b.len()
    }

    /// The RAM code versions of what was found, under the 6502 rule with
    /// `opts`: one per form of each run of instructions (source ids become
    /// [`relift_ramcode::Place::src`]; the 6502 has one mode, 0).
    #[must_use]
    pub fn versions(&self, opts: &relift_cpu_mos6502::Options) -> relift_ramcode::Versions {
        let found: Vec<relift_ramcode::Found> = self
            .ram
            .iter()
            .flat_map(|(l, forms)| {
                forms.values().map(move |f| relift_ramcode::Found {
                    at: relift_ramcode::Place {
                        src: l.src.0,
                        ctx: 0,
                        off: u64::from(l.off),
                    },
                    addr: u64::from(l.addr),
                    bytes: f.raw.clone(),
                })
            })
            .collect();
        relift_ramcode::Versions::build(&found, &Mask6502(opts.clone()))
    }

    pub(crate) fn miss(&mut self, at: Loc, m: Miss) {
        self.unresolved.entry(at).or_default().insert(m);
    }
}
