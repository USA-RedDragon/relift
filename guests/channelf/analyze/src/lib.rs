//! Fairchild Channel F code discovery over the lifted F8 IR.
//!
//! The BIOS PSUs and the cartridge are one 64 KiB space ([`Image`]). Paths
//! of abstract states (each register and scratchpad byte a known constant
//! or unknown) run from the reset vector `0x0000` and from the cartridge
//! entry [`CART_ENTRY`], where the BIOS jumps once it has seen the
//! cartridge's `0x55` at `0x0800` (the public Channel F hardware notes:
//! Sean Riddle's pages, the veswiki). Each address keeps up to
//! [`Config::states`] distinct states, then joins further arrivals, so a subroutine
//! called from a few places returns to each, and `PK`, `LR P0,Q` and `POP`
//! reach the addresses the path put in K, Q or PC1, including those read
//! from a table at a known address. On a board with a 3853, the bytes the
//! code writes to the vector ports `0x0C` and `0x0D` give an interrupt
//! handler root. A return whose address is not known goes back to the
//! instruction after one of the calls found (all of which are roots of
//! their own). On the multicart each path also carries the bank register,
//! which stores to `0x3000` set and a store through an unknown address
//! forgets; each instruction is keyed by its address and its source (the
//! bank for the window at `0x0800-0x27FF`, as the runtime's
//! `channelf_code_source` names it), and a window target under an unknown
//! bank is followed in every bank, the runtime's dispatch picking the one
//! the register selects. Misses on such assumed paths are kept apart
//! ([`Report::guessed`]). Any other transfer with no known target and a
//! target with no fixed bytes (RAM, missing BIOS) are reported, never run.

mod image;
mod mapped;
pub use mapped::analyze;

use std::collections::{BTreeMap, BTreeSet};

use relift_channelf_formats::Board;
use relift_cpu_f8::{F8, Options, SyncPolicy, lift_bytes};

pub use image::{
    BANK_REGISTER, BIOS_LEN, FIXED_SOURCE, Image, MULTI_BANKS, MULTI_WINDOW, RAM3853, Source,
    io_map,
};

/// Where the BIOS enters the cartridge.
pub const CART_ENTRY: u16 = 0x0802;

/// The reset vector.
pub const RESET: u16 = 0x0000;

/// The 3853 port that takes the vector's high byte.
pub const VECTOR_HI_PORT: u8 = 0x0C;

/// The 3853 port that takes the vector's low byte.
pub const VECTOR_LO_PORT: u8 = 0x0D;

/// The lift options discovery and the guest share.
#[must_use]
pub fn options(board: Board) -> Options {
    Options {
        map: io_map(board),
        sync: SyncPolicy::IoStores,
    }
}

/// The frontend over the board's map.
#[must_use]
pub fn frontend(board: Board) -> F8 {
    F8 {
        map: io_map(board),
        sync: SyncPolicy::IoStores,
    }
}

/// Discovery limits.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Distinct states kept at one address before they are joined.
    pub states: usize,
    /// Blocks run before discovery gives up.
    pub steps: usize,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            states: 24,
            steps: usize::MAX,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target whose bytes are not fixed (RAM, open bus, no BIOS).
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// A vector with a byte not known written to a 3853 vector port.
    Vector,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `channelf_code_source` names it.
    pub src: Source,
    /// The CPU address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The multicart banks window code was found in.
    pub banks: BTreeSet<Source>,
    /// Window targets followed in every bank because the bank was not
    /// known.
    pub all_banks: BTreeSet<u16>,
    /// Window instructions that may write the bank register, after which
    /// the next instruction comes from the bank then selected.
    pub switches: BTreeSet<Loc>,
    /// Transfers and accesses discovery could not follow, by the
    /// instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// Misses on paths that assume a bank: kept apart, not lifted, and a
    /// stop if the runtime ever reaches them.
    pub guessed: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The interrupt handler roots from the 3853 vector writes.
    pub vectors: BTreeSet<u16>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<u16>,
    /// Blocks run.
    pub steps: usize,
    /// Discovery stopped at its step budget.
    pub truncated: bool,
}

impl Report {
    /// Whether discovery found every transfer's targets.
    #[must_use]
    pub fn complete(&self) -> bool {
        self.unresolved.is_empty() && !self.truncated
    }

    /// Whether an instruction was found at `addr` in any source.
    #[must_use]
    pub fn has(&self, addr: u16) -> bool {
        self.code.keys().any(|l| l.addr == addr)
    }

    fn miss(&mut self, at: Loc, m: Miss, guess: bool) {
        let set = if guess {
            &mut self.guessed
        } else {
            &mut self.unresolved
        };
        set.entry(at).or_default().insert(m);
    }
}
