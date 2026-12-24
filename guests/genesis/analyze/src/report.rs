//! What the discovery found: per CPU the instructions, functions, blocks,
//! resolved and unresolved indirect transfers and the stops that end
//! paths; the Z80 images with the runs that made them.

use std::collections::{BTreeMap, BTreeSet};

pub use crate::engine::{Access, Site};
pub use crate::eval::Stop;
pub use crate::upload::{Moment, Run};

/// Why a transfer is left open: the lifted program stops there with a
/// report when it is reached.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Open {
    /// An indirect jump or call whose targets are not known: how it was
    /// tried.
    Indirect(String),
    /// A transfer into RAM, where no code was found.
    Ram(u32),
    /// Bytes that are no instruction (or run off the image).
    Invalid,
}

impl Open {
    /// The name in the report.
    #[must_use]
    pub fn name(&self) -> String {
        match self {
            Open::Indirect(h) => format!("indirect: {h}"),
            Open::Ram(a) => format!("ram-target {a:06x}"),
            Open::Invalid => "invalid".into(),
        }
    }
}

/// The code of one CPU.
#[derive(Clone, Debug, Default)]
pub struct Code {
    /// Instruction address and length.
    pub instructions: BTreeMap<u32, u8>,
    /// Function entries and how each was found (`vector:vblank`, `call`,
    /// `icall`, `ijmp`, `exception`).
    pub functions: BTreeMap<u32, String>,
    /// Basic blocks: start and end (exclusive).
    pub blocks: Vec<(u32, u32)>,
    /// Indirect transfer sites.
    pub indirect: BTreeMap<u32, Site>,
    /// Open transfers and their sites.
    pub unresolved: BTreeMap<u32, BTreeSet<Open>>,
    /// Indirect calls whose targets are unknown, after which the walk went
    /// on as if they returned (they stay in `unresolved`).
    pub assumed_returns: BTreeSet<u32>,
    /// Instructions whose block ends every path through them.
    pub stops: BTreeMap<u32, Stop>,
    /// Abstract states the walk ran.
    pub steps: u64,
    /// The walk ran out of steps.
    pub truncated: bool,
}

impl Code {
    /// The bytes the instructions cover.
    #[must_use]
    pub fn instruction_bytes(&self) -> u64 {
        self.instructions.values().map(|l| u64::from(*l)).sum()
    }
}

/// One Z80 RAM image the 68000 uploads.
#[derive(Clone, Debug)]
pub struct Image {
    /// The 8 KiB; bytes never written are 0.
    pub bytes: Vec<u8>,
    /// How many bytes the 68000 wrote.
    pub written: usize,
    /// The lowest and highest written byte, end exclusive.
    pub extent: Option<(u16, u16)>,
    /// SHA-256 of `bytes`, hex.
    pub sha256: String,
    /// When it was taken.
    pub moment: Moment,
    /// The run that made it (an index into [`Report::runs`]).
    pub run: usize,
    /// The Z80 code in it, from 0x0000 and the IM 1 vector 0x0038.
    pub code: Code,
    /// Z80 stores at constant addresses into bytes of its own code: the
    /// code patches itself there.
    pub self_modified: BTreeSet<u16>,
}

/// The discovery of one cartridge.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// The 68000 code.
    pub m68k: Code,
    /// The 68000 instructions that write the Z80 RAM window.
    pub upload_sites: BTreeSet<u32>,
    /// The concrete runs of those instructions' frames.
    pub runs: Vec<Run>,
    /// The images they made, distinct.
    pub images: Vec<Image>,
    /// 68000 accesses at constant device addresses.
    pub accesses: BTreeSet<Access>,
    /// Rounds of table bounding.
    pub rounds: u32,
}
