//! Commodore 64 code discovery over the lifted 6510 IR.
//!
//! The address space is banked ([`Image`]): the PLA decides from the 6510
//! port's LORAM, HIRAM and CHAREN lines and the cartridge's EXROM and GAME
//! lines which part answers an address (RAM, BASIC, KERNAL, character ROM,
//! ROML, ROMH, the I/O area), and the runtime's `rl_c64_source` numbers
//! them ([`Source`]). Paths of abstract states (each register, each byte of
//! zero page, the stack page and the OS vector page, and the port's two
//! registers a known constant or unknown) run from the seeds:
//!
//! - the RESET, NMI and IRQ entry blocks, which read their vectors from the
//!   KERNAL (or the Ultimax cartridge's ROMH);
//! - the `SYS` target of a program's BASIC stub, else its load address
//!   unless that is `$0801`;
//! - a cartridge's autostart vectors at `$8000` and `$8002` when the
//!   `CBM80` signature follows;
//! - the KERNAL jump table, `$FF81-$FFF3`, when a KERNAL is present;
//! - `extra` roots the caller names.
//!
//! Stores to `$00` and `$01` set the port, so the mode is known after the
//! KERNAL's own `$2F` and `$37`; a store through an unknown address forgets
//! it. A target under a known mode is found in the one source that shows
//! there; under an unknown mode it is found in every source that can show
//! there (and listed in [`Report::all_modes`]). Each instruction is keyed by
//! its address and its source, so the same address in RAM and in the KERNAL
//! is two instructions. An indirect `JMP` or an entry block whose pointer
//! is in RAM uses the bytes known on the current path. Interrupt handlers
//! may also use a pair installed together on a single path in the OS
//! vectors at `$0300-$03FF` or the hardware vectors at `$FFFA-$FFFF`.
//! A missing pair or an unknown write leaves a computed transfer unresolved. At sync, unmasked interrupt writes invalidate RAM facts.
//! `RTS` goes where the stack says, otherwise back to the
//! instruction after a `JSR`. Discovery follows `BRK` to the interrupt
//! vector and separately resumes at PC + 2. Its interrupt frame is not a
//! candidate for an unknown `RTS`. The NMI and IRQ entries start
//! from every mode seen. Any other transfer with no known target, code in
//! the I/O area, the character ROM, nothing, or RAM bytes the image does
//! not hold, an instruction that does not lift and an instruction in a ROM
//! that changes the mode and goes on in another source are reported, never
//! run.

mod image;
mod mapped;

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_mos6502::{ENTRY, Entry, Options, SyncPolicy, Variant, lift_bytes};

pub use image::{
    CartError, Image, LINES_ALL, ROM_8K, Region, SRC_BASIC, SRC_CHAR, SRC_IO, SRC_KERNAL, SRC_OPEN,
    SRC_RAM, SRC_ROMH, SRC_ROML, Source, io_map, lines_of, region,
};
pub use mapped::analyze;

/// The CPU: the MOS 6510, the NMOS 6502 core with the port at `$0000`.
pub const VARIANT: Variant = Variant::Mos6510;

/// The interrupt entries the guest lifts, in [`Entry`] order.
pub const ENTRIES: [Entry; 3] = [Entry::Irq, Entry::Nmi, Entry::Reset];

/// The signature after a cartridge's autostart vectors, at `$8004`.
pub const CBM80: [u8; 5] = [0xC3, 0xC2, 0xCD, 0x38, 0x30];

/// The first and last entry of the KERNAL's jump table.
pub const JUMP_TABLE: (u16, u16) = (0xFF81, 0xFFF3);

/// The lift options discovery and the guest share; `ultimax` for a
/// cartridge in Ultimax mode.
#[must_use]
pub fn options(ultimax: bool) -> Options {
    Options {
        map: io_map(ultimax),
        sync: SyncPolicy::IoStores,
        variant: VARIANT,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend(ultimax: bool) -> relift_cpu_mos6502::Mos6502 {
    let mut fe = relift_cpu_mos6502::Mos6502::with_variant(io_map(ultimax), VARIANT);
    fe.sync = SyncPolicy::IoStores;
    fe
}

/// Discovery limits.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Distinct states kept at one block before they are joined.
    pub states: usize,
    /// Blocks run before discovery gives up.
    pub steps: usize,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            states: 64,
            steps: 2_000_000,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target where the image has no code bytes: the I/O area, the
    /// character ROM, nothing, a ROM the image set lacks, RAM it does not
    /// load.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// An instruction in a ROM that changes the port and goes to an address
    /// its own ROM has bytes at but another source now shows: a direct
    /// transfer inside the unit would run the wrong code.
    SourceSwitch,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `rl_c64_source` numbers it.
    pub src: Source,
    /// The CPU address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The sources code was found in.
    pub sources: BTreeSet<Source>,
    /// Targets found in every source that can show there because the mode
    /// was not known.
    pub all_modes: BTreeSet<u16>,
    /// Transfers discovery could not follow, by the instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<Loc>,
    /// The targets indirect jumps and entry blocks were resolved to through
    /// stored vectors.
    pub vectors: BTreeMap<Loc, BTreeSet<u16>>,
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
}
fn real(key: u64) -> u16 {
    (key & 0xFFFF) as u16
}

fn is_entry(key: u64) -> bool {
    key & !0xFFFF == ENTRY
}

fn entry_pointer(at: u64) -> u16 {
    if at == Entry::Nmi.addr() {
        0xFFFA
    } else if at == Entry::Reset.addr() {
        0xFFFC
    } else {
        0xFFFE
    }
}

fn cbm80_vectors(img: &Image) -> Vec<u16> {
    let at = |a: u16| img.byte_in(a, SRC_ROML);
    let sig = (0..5u16).all(|k| at(0x8004 + k) == Some(CBM80[usize::from(k)]));
    if !sig {
        return Vec::new();
    }
    [0x8000u16, 0x8002]
        .into_iter()
        .filter_map(|a| Some(u16::from_le_bytes([at(a)?, at(a + 1)?])))
        .collect()
}

/// The RAM bytes discovery follows: zero page, the stack page and the OS
/// vector page (`$0200-$03FF`).
pub const RAM_LEN: usize = 0x400;

/// Whether `a` is where a vector lives that discovery follows across
/// stores: the OS vector page and the hardware vectors at `$FFFA-$FFFF`.
#[must_use]
pub fn is_vector(a: u16) -> bool {
    (0x0300..0x0400).contains(&a) || a >= 0xFFFA
}
