//! Watara Supervision code discovery over the lifted 65SC02 IR.
//!
//! The cartridge is banked space ([`Image`]): the window at `0x8000-0xBFFF`
//! shows the bank bits 5-7 of the system control register `0x2026` select,
//! and the image's last bank is fixed at `0xC000-0xFFFF`, where the vectors
//! are. Paths of abstract states (each register, zero page and stack page
//! byte and the window's bank a known constant or unknown) run from the
//! RESET, NMI and IRQ entry blocks, which read their vectors from the fixed
//! bank. Stores to `0x2026` set the bank; a store through an unknown address
//! forgets it. A target in the window under a known bank is found in that
//! bank; under an unknown bank it is found in every bank the cartridge has,
//! and the runtime's dispatch picks the one the window shows. Each
//! instruction is keyed by its address and its source (the bank, or the fixed region, as the
//! runtime's `sv_code_source` names it), so the same address in two banks is
//! two instructions. `JMP (abs)` and `JMP (abs,X)` reach their targets when
//! the pointer and the index are known; `RTS` when the stack is, otherwise
//! it goes back to the calls to that entry under that mapping. If the
//! scoped walk exceeds six visits per cartridge byte, discovery restarts
//! with the ambient return banks shared across all calls.
//! The NMI and IRQ entries start from the join of every state
//! found. A direct transfer to work RAM with a known JMP opcode store
//! admits an opcode-checked jump with live operands. Any other transfer
//! with no known target, other code below `0x8000`, an
//! instruction that does not lift are reported, never run. A window store
//! that may select another bank continues through live dispatch.

mod image;
mod mapped;
mod tables;
pub use mapped::{add_roots, analyze};

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_mos6502::{ENTRY, Entry, Options, SyncPolicy, Variant, lift_bytes};

const RAM_LEN: usize = 0x200;
pub use image::{
    BANK, FIXED, FIXED_SOURCE, Image, MAX_BANKS, RAM_SOURCE, SYS, Source, WINDOW, io_map,
};

/// The CPU: the 65SC02 (CMOS instructions, no bit instructions, no WAI or
/// STP).
pub const VARIANT: Variant = Variant::Sc02;

/// The interrupt entries the guest lifts, in [`Entry`] order.
pub const ENTRIES: [Entry; 3] = [Entry::Irq, Entry::Nmi, Entry::Reset];

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
        variant: VARIANT,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend() -> relift_cpu_mos6502::Mos6502 {
    let mut fe = relift_cpu_mos6502::Mos6502::with_variant(io_map(), VARIANT);
    fe.sync = SyncPolicy::IoStores;
    fe
}

/// Discovery limits.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Blocks run before discovery gives up.
    pub steps: usize,
}

impl Default for Config {
    fn default() -> Config {
        Config { steps: usize::MAX }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target below `0x8000` (work RAM, VRAM, registers, open bus): code
    /// there is not in the cartridge's bytes.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// An instruction in the window that changes the bank and goes on in
    /// the window, where the next instruction comes from the new bank.
    WindowSwitch,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `sv_code_source` names it.
    pub src: Source,
    /// The CPU address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// Window stores whose successor must be fetched from the live bank.
    pub switches: BTreeSet<Loc>,
    /// The banks window code was found in.
    pub banks: BTreeSet<Source>,
    /// Window targets found under every bank because the bank was not
    /// known.
    pub all_banks: BTreeSet<u16>,
    /// Transfers discovery could not follow, by the instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<Loc>,
    /// Blocks run.
    pub steps: usize,
    /// The scoped call walk exceeded its cost limit. The unrestricted
    /// ambient return walk supplied this result instead.
    pub ambient_returns: bool,
    /// Discovery stopped at its step budget.
    pub truncated: bool,
}

impl Report {
    /// Whether discovery found every transfer's targets.
    #[must_use]
    pub fn complete(&self) -> bool {
        self.unresolved.is_empty() && !self.truncated
    }
}

fn real(key: u64) -> u16 {
    (key & 0xFFFF) as u16
}

fn is_entry(key: u64) -> bool {
    key & !0xFFFF == ENTRY
}

/// Direct calls and jumps to a work RAM instruction, keyed by transfer site.
fn direct_ram(code: &BTreeMap<Loc, Vec<u8>>) -> impl Iterator<Item = (Loc, u16)> {
    code.iter()
        .filter_map(|(&site, bytes)| match bytes.as_slice() {
            [0x20 | 0x4C, lo, hi] if site.src != RAM_SOURCE && *hi < 0x20 => {
                Some((site, u16::from_le_bytes([*lo, *hi])))
            }
            _ => None,
        })
}

fn ram(addr: u16) -> Loc {
    Loc {
        src: RAM_SOURCE,
        addr,
    }
}

/// Transfers to installed JMPs. The target word starts one byte after the opcode.
fn ram_jumps(code: &BTreeMap<Loc, Vec<u8>>) -> BTreeSet<(Loc, u16)> {
    direct_ram(code)
        .filter(|&(_, addr)| code.contains_key(&ram(addr)))
        .collect()
}

/// A known store is evidence for a candidate, not a guarantee at execution:
/// the runtime checks its opcode again at each entry.
fn install_jumps(report: &mut Report, stores: &BTreeSet<u16>) {
    if stores.is_empty() {
        return;
    }
    let slots: BTreeSet<_> = direct_ram(&report.code)
        .map(|(_, addr)| addr)
        .filter(|addr| stores.contains(addr))
        .collect();
    for addr in slots {
        report.code.insert(ram(addr), vec![0x4C, 0, 0]);
    }
    for (site, addr) in ram_jumps(&report.code) {
        if let Some(misses) = report.unresolved.get_mut(&site) {
            misses.remove(&Miss::NoCode(addr));
            if misses.is_empty() {
                report.unresolved.remove(&site);
            }
        }
        report
            .unresolved
            .entry(ram(addr))
            .or_default()
            .insert(Miss::Computed);
    }
}
