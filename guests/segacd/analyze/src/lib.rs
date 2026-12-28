//! Build-time code discovery for the user's own Mega-CD and Sega CD BIOS,
//! with no trace and no per-BIOS input, so the BIOS runs lifted on both
//! 68000s instead of a high-level stand-in.
//!
//! The boot ROM (128 KiB, at `$000000` of the main CPU when no cartridge
//! is in) holds the main CPU's vectors and boot code and, usually
//! compressed, the sub CPU's BIOS program. The main walk starts at the
//! reset vector and every exception and interrupt vector and runs the
//! lifted IR of each instruction (`relift-cpu-m68k`) on abstract values
//! with `relift-discover`, as the Genesis discovery does.
//!
//! The sub BIOS comes from running, concretely on the same lifted blocks,
//! each main frame that writes the PRG-RAM window at `$020000` (the bank
//! in `$A12003`), from its call contexts, with the gate array registers
//! modelled; the image is the PRG-RAM the main CPU leaves when it lets the
//! sub CPU out of reset. The sub walk starts at the sub vectors at
//! PRG-RAM `$000000` and at every `JMP` or `JSR` absolute long entry of
//! the jump table at `$5F00-$5FFF` (the BIOS calls such as `_CDBIOS`,
//! `_BURAM` and the interrupt hooks) and its targets.
//!
//! Every transfer either walk cannot resolve is reported with its site;
//! the walk never guesses past one. The optional disc SP is mapped at
//! `$6000` for the sub walk only. The disc IP is not discovered.

mod analysis;
mod arch;
mod boot;
mod cdc_load;
mod report;
mod sub_table;

use relift_discover::{engine, eval};

pub use analysis::{
    Config, analyze, analyze_boot, analyze_boot_media, analyze_mode1, analyze_mode1_cartridge,
    analyze_with_sp, vector_name,
};
pub use arch::{BIOS_LEN, IP_BASE, JUMP_TABLE, PRG_RAM_LEN, SP_BASE};
pub use boot::Z80Moment;
pub use report::{Access, Code, Moment, Open, Report, Run, Site, Slot, Stats, Stop, SubImage};
