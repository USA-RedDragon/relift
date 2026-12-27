//! Odyssey 2 / Videopac code discovery over the lifted MCS-48 IR.
//!
//! The BIOS (the 8048's internal 1 KiB at `0x000`) and the cartridge
//! windows (`0x400-0xBFF` and `0xC00-0xFFF`) are one 4 KiB program space
//! ([`Image`]), with the cartridge page the board selects from P1 or its
//! latch. Paths of abstract states (each register, internal RAM byte, P1,
//! the A11 latch of `SEL MB0`/`SEL MB1` and the latch board's page latch a
//! known constant or unknown) run from the reset vector [`RESET`] and the
//! interrupt vectors [`EXTERNAL`] and [`TIMER`]. The BIOS enters the
//! cartridge by its own jumps and calls, which discovery follows, so the
//! cartridge's entries are found from the BIOS's code (the public Odyssey 2
//! programming notes). Each instruction is keyed by its address and its
//! source (the BIOS or a cartridge page, as the runtime's `o2_code_source`
//! names it), so the same address in two pages is two instructions. A
//! cartridge target whose page is not known is followed in every page the
//! board has. Paths with different A11 values stay separate at joins;
//! the runtime's dispatch picks the code of the page mapped at run time.
//! Misses on such assumed paths are kept apart ([`Report::guessed`]): those
//! bytes may not be code, and the runtime stops if one is ever reached.
//! Each address keeps up to [`Config::states`] distinct states per source,
//! then joins them, so a subroutine called from a few places returns to
//! each; `JMPP @A` and `MOVP` reach the addresses and bytes of tables at a
//! known page. The interrupt vectors start from the joined page mapping;
//! handler writes invalidate RAM and page choices at unmasked sync points.
//! Unknown returns resume at call continuations. Other unknown targets and
//! addresses with no bytes (no BIOS) are reported, never run.

mod image;
mod mapped;

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_mcs48::{Mcs48, Options, Ram, SyncPolicy, lift_bytes, regs};
use relift_ir::Op;

pub use image::{BIOS_LEN, BIOS_SOURCE, CART_BASE, Image, SPACE, Source, io_map};
pub use mapped::analyze;

/// The reset vector.
pub const RESET: u16 = 0x000;

/// The external interrupt vector (the video chip's interrupt on INT).
pub const EXTERNAL: u16 = 0x003;

/// The timer interrupt vector.
pub const TIMER: u16 = 0x007;

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
        ram: Ram::B64,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend() -> Mcs48 {
    Mcs48 {
        map: io_map(),
        sync: SyncPolicy::IoStores,
        ram: Ram::B64,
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
            steps: 2_000_000,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target whose bytes are not known: no BIOS or outside program
    /// space.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `o2_code_source` names it.
    pub src: Source,
    /// The program address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The cartridge pages code was found in.
    pub pages: BTreeSet<usize>,
    /// Cartridge targets followed in every page because the page was not
    /// known.
    pub all_pages: BTreeSet<u16>,
    /// Cartridge instructions that write P1 or the page latch, after which
    /// the next instruction comes from the page then mapped.
    pub switches: BTreeSet<Loc>,
    /// Transfers and accesses discovery could not follow, by the
    /// instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// Misses on paths that assume a page or A11 value: kept apart, not
    /// lifted, and a stop if the runtime ever reaches them.
    pub guessed: BTreeMap<Loc, BTreeSet<Miss>>,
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
