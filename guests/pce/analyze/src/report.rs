//! What discovery found.

use std::collections::{BTreeMap, BTreeSet};

use crate::eval::Mprs;

/// Where an instruction's bytes come from.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum CodeSrc {
    /// HuCard ROM at this image offset.
    Rom {
        /// The offset of the first byte in the normalized image.
        offset: u32,
    },
    /// Work RAM holding these bytes (the instruction's own).
    Ram {
        /// The bytes.
        bytes: Vec<u8>,
    },
}

/// An instruction: its 21-bit physical address (its identity), the
/// logical address it runs at (which its lifted block names) and its
/// bytes.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The physical address.
    pub phys: u32,
    /// The logical address.
    pub logical: u16,
    /// Its bytes.
    pub src: CodeSrc,
}

/// An instruction found, with the MPR contexts it runs in.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Insn {
    /// The length in bytes.
    pub len: u8,
    /// Every MPR context a path reached it with (at most
    /// [`FORMS_MAX`]; [`Insn::more`] says when there were more).
    pub forms: BTreeSet<Mprs>,
    /// More contexts reached it than `forms` keeps.
    pub more: bool,
}

/// The most MPR contexts kept per instruction.
pub const FORMS_MAX: usize = 64;

/// Where a miss is: the logical address and, when the MPR of its page is
/// known, the physical one, with the MPRs at the time.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Site {
    /// The logical address.
    pub logical: u16,
    /// The physical address, when known.
    pub phys: Option<u32>,
    /// The MPRs.
    pub mprs: Mprs,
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
    /// Code on a page whose MPR is not known.
    BankUnknown,
    /// Code in the SF2 window while the window is not known.
    WindowUnknown,
    /// Code in work RAM whose bytes are not known.
    RamUnknown,
    /// A transfer to the I/O page or an unused bank.
    Unmapped,
    /// Bytes that do not lift.
    Lift,
    /// An interrupt vector read through an MPR7 that is not known.
    Vector,
}

impl UnresolvedKind {
    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            UnresolvedKind::Jump => "jump",
            UnresolvedKind::Call => "call",
            UnresolvedKind::Return => "return",
            UnresolvedKind::BankUnknown => "bank-unknown",
            UnresolvedKind::WindowUnknown => "window-unknown",
            UnresolvedKind::RamUnknown => "ram-unknown",
            UnresolvedKind::Unmapped => "unmapped",
            UnresolvedKind::Lift => "lift",
            UnresolvedKind::Vector => "vector",
        }
    }
}

/// An interrupt vector of bank 0's table.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Vector {
    /// IRQ2 and BRK, `$FFF6`.
    Irq2,
    /// IRQ1 (the VDC), `$FFF8`.
    Irq1,
    /// The timer, `$FFFA`.
    Timer,
    /// NMI, `$FFFC`.
    Nmi,
    /// RESET, `$FFFE`.
    Reset,
}

impl Vector {
    /// Every vector, in table order.
    pub const ALL: [Vector; 5] = [
        Vector::Irq2,
        Vector::Irq1,
        Vector::Timer,
        Vector::Nmi,
        Vector::Reset,
    ];

    /// The logical address of its table slot.
    #[must_use]
    pub fn addr(self) -> u16 {
        match self {
            Vector::Irq2 => 0xFFF6,
            Vector::Irq1 => 0xFFF8,
            Vector::Timer => 0xFFFA,
            Vector::Nmi => 0xFFFC,
            Vector::Reset => 0xFFFE,
        }
    }

    /// The lifter's interrupt entry.
    #[must_use]
    pub fn entry(self) -> relift_cpu_mos6502::Entry {
        use relift_cpu_mos6502::Entry;
        match self {
            Vector::Irq2 => Entry::Irq2,
            Vector::Irq1 => Entry::Irq,
            Vector::Timer => Entry::Timer,
            Vector::Nmi => Entry::Nmi,
            Vector::Reset => Entry::Reset,
        }
    }

    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Vector::Irq2 => "irq2",
            Vector::Irq1 => "irq1",
            Vector::Timer => "timer",
            Vector::Nmi => "nmi",
            Vector::Reset => "reset",
        }
    }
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
    /// Computed transfers split by the values of an index register.
    pub split: u64,
}

/// Discovery's result. Every map is ordered, so a report is the same on
/// every run.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Every instruction found.
    pub instructions: BTreeMap<Loc, Insn>,
    /// The entry points: vector handlers, call targets and computed
    /// targets.
    pub entries: BTreeSet<Loc>,
    /// The handlers each interrupt vector reached, with the MPR context
    /// the interrupt was taken in.
    pub vectors: BTreeMap<Vector, BTreeSet<(Loc, Mprs)>>,
    /// The SF2 windows code was found in (bank `$40-$7F` code only).
    pub windows: BTreeSet<u8>,
    /// Transfers and fetches with no known code.
    pub unresolved: BTreeMap<Site, BTreeSet<UnresolvedKind>>,
    /// Counts.
    pub stats: Stats,
}

impl Report {
    /// The instructions at physical `phys`.
    pub fn at(&self, phys: u32) -> impl Iterator<Item = (&Loc, &Insn)> {
        self.instructions
            .iter()
            .filter(move |(l, _)| l.phys == phys)
    }

    /// Whether an instruction was found at physical `phys`.
    #[must_use]
    pub fn found(&self, phys: u32) -> bool {
        self.at(phys).next().is_some()
    }

    /// The unresolved sites with a kind in `kinds`.
    #[must_use]
    pub fn count(&self, kinds: &[UnresolvedKind]) -> usize {
        self.unresolved
            .values()
            .filter(|k| k.iter().any(|x| kinds.contains(x)))
            .count()
    }

    /// The ROM image offsets of every byte of every instruction found.
    #[must_use]
    pub fn rom_bytes(&self) -> BTreeSet<u32> {
        self.instructions
            .iter()
            .filter_map(|(l, i)| match l.src {
                CodeSrc::Rom { offset } => Some((offset, i.len)),
                CodeSrc::Ram { .. } => None,
            })
            .flat_map(|(o, n)| (0..u32::from(n)).map(move |k| o + k))
            .collect()
    }
}
