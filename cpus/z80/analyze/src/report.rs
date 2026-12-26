use std::collections::{BTreeMap, BTreeSet};

#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum CodeSrc {
    Rom { bank: u32 },
    Ram { bytes: Vec<u8> },
    Bios,
    Open,
    Cart { unit: u32 },
}

#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    pub addr: u16,
    pub src: CodeSrc,
}

impl Loc {
    #[must_use]
    pub fn rom_offset(&self) -> Option<u32> {
        match self.src {
            CodeSrc::Rom { bank } => Some(bank * 0x4000 + u32::from(self.addr & 0x3FFF)),
            CodeSrc::Ram { .. } | CodeSrc::Bios | CodeSrc::Open | CodeSrc::Cart { .. } => None,
        }
    }

    #[must_use]
    pub fn slot(&self) -> u8 {
        (self.addr >> 14) as u8
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum UnresolvedKind {
    Jump,
    Call,
    Return,
    BankUnknown,
    RamUnknown,
    CartRam,
    /// Code in RAM that no block copy from code wrote.
    RamUnwritten,
    /// A return from an interrupt handler after it loaded the stack pointer
    /// from memory: a switch to another thread's stack.
    StackSwitch,
    /// A jump into a shared epilogue whose `inc sp` and pops do not unwind
    /// the function's frame to its return address: at run time it returns
    /// into another frame.
    StackImbalance,
}

impl UnresolvedKind {
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            UnresolvedKind::Jump => "jump",
            UnresolvedKind::Call => "call",
            UnresolvedKind::Return => "return",
            UnresolvedKind::BankUnknown => "bank-unknown",
            UnresolvedKind::RamUnknown => "ram-unknown",
            UnresolvedKind::CartRam => "cart-ram",
            UnresolvedKind::RamUnwritten => "ram-unwritten",
            UnresolvedKind::StackSwitch => "stack-switch",
            UnresolvedKind::StackImbalance => "stack-imbalance",
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    pub steps: u64,
    pub keys: usize,
    pub runs: u64,
    pub truncated: bool,
}

#[derive(Clone, Debug, Default)]
pub struct Report {
    pub instructions: BTreeMap<Loc, u8>,
    /// Concrete encodings for a machine with copied code. A flash instruction
    /// may have multiple encodings when it spans a mapper window boundary.
    pub encodings: BTreeMap<Loc, BTreeSet<Vec<u8>>>,
    pub entries: BTreeSet<Loc>,
    pub unresolved: BTreeMap<Loc, BTreeSet<UnresolvedKind>>,
    pub assumed_returns: BTreeSet<Loc>,
    pub mappings: BTreeSet<[u32; 3]>,
    pub stats: Stats,
}

impl Report {
    #[must_use]
    pub fn rom_offsets(&self) -> BTreeSet<u32> {
        self.instructions
            .keys()
            .filter_map(Loc::rom_offset)
            .collect()
    }

    #[must_use]
    pub fn units(&self) -> BTreeSet<(u32, u8)> {
        self.instructions
            .keys()
            .filter_map(|l| match l.src {
                CodeSrc::Rom { bank } => Some((bank, l.slot())),
                CodeSrc::Ram { .. } | CodeSrc::Bios | CodeSrc::Open | CodeSrc::Cart { .. } => None,
            })
            .collect()
    }
}
