//! What the discovery found: the lifted units (block addresses, so an
//! instruction found in two modes is two units), functions, indirect
//! transfers and every transfer left open.

use std::collections::{BTreeMap, BTreeSet};

pub use relift_discover::engine::Site;
pub use relift_discover::eval::Stop;

/// Why a transfer is left open: the lifted program stops there with a
/// report when it is reached, and nothing is interpreted.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Miss {
    /// An indirect jump, call or return whose targets are not known: how
    /// it was tried.
    Indirect(String),
    /// A transfer into work RAM: code copied there at run time.
    Ram,
    /// Bytes that are no instruction, or not in ROM.
    Invalid,
    /// A transfer to a 24-bit address in a mode the walk does not know.
    Mode,
}

impl Miss {
    /// The name in the report.
    #[must_use]
    pub fn name(&self) -> String {
        match self {
            Miss::Indirect(h) => format!("indirect: {h}"),
            Miss::Ram => "ram-code".into(),
            Miss::Invalid => "invalid".into(),
            Miss::Mode => "mode-unknown".into(),
        }
    }
}

/// The discovery of one cartridge.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each lifted unit: block address (the 24-bit address with the mode
    /// field above it, `relift-cpu-w65c816`'s `block_addr`) and length.
    pub instructions: BTreeMap<u32, u8>,
    /// The units per bank of the 24-bit address.
    pub banks: BTreeMap<u8, BTreeSet<u32>>,
    /// Function entries (block addresses) and how each was found
    /// (`vector:reset`, `vector:nmi`, `call`, `icall`, `ijmp`).
    pub functions: BTreeMap<u32, String>,
    /// Indirect transfer sites (block addresses) and their targets (block
    /// addresses).
    pub indirect: BTreeMap<u32, Site>,
    /// Open transfers: keyed by the site's block address, by the target's
    /// block address for a transfer into RAM, or by the 24-bit address for
    /// a target whose mode is unknown.
    pub misses: BTreeMap<u32, BTreeSet<Miss>>,
    /// Transfers into work RAM: target block addresses (or 24-bit addresses
    /// when the mode is unknown).
    pub ram_code: BTreeSet<u32>,
    /// Indirect calls whose targets are unknown, after which the walk went
    /// on as if they returned.
    pub assumed_returns: BTreeSet<u32>,
    /// Units whose block ends every path through them.
    pub stops: BTreeMap<u32, Stop>,
    /// The modes (E, M and X as `Mode::bits`) the interrupt handlers were
    /// walked in.
    pub handler_modes: BTreeSet<u8>,
    /// How many 24-bit addresses were lifted in more than one mode.
    pub multi_mode: usize,
    /// Abstract states the walk ran.
    pub steps: u64,
    /// The walk ran out of steps.
    pub truncated: bool,
    /// Rounds of table bounding.
    pub rounds: u32,
}

impl Report {
    /// The units at the 24-bit address `addr`, one per mode.
    #[must_use]
    pub fn units_at(&self, addr: u32) -> Vec<u32> {
        self.instructions
            .keys()
            .copied()
            .filter(|b| b & 0xFF_FFFF == addr & 0xFF_FFFF)
            .collect()
    }
}
