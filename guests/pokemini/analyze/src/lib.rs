//! Pokémon Mini code discovery over the lifted S1C88 IR, on the shared
//! engine of `relift-discover`.
//!
//! The walk runs the lifted IR of each instruction (`relift-cpu-s1c88`) on
//! abstract values from the cartridge's vector slots at `$2102 + 6n`: the
//! reset slot entered as the BIOS leaves the CPU (the code banks and the
//! data pages 0), every other slot that is not blank as an interrupt
//! handler. A unit is a block address ([`relift_cpu_s1c88::block_of`]): a
//! logical address at or above `$8000` is placed in the bank CB holds, and
//! NB and CB are part of a frame's context, so `LD NB,#nn` and a far jump
//! give the bank, and a return gives back the bank its call pushed. The
//! BIOS (`$0000` to `$0FFF`) is the runtime's HLE: a call, jump or `INT`
//! into it is recorded as a boundary and returns to the caller, never
//! followed. Code stored to RAM is lifted from the bytes the
//! previous round saw stored. A transfer with no known target is a miss in
//! the report ([`Report::stop_report`]), never run.
//!
//! Compare and branch pairs refine the accumulator on each edge. When a
//! finite index survives address arithmetic, the walk reads only those
//! table entries. An indirect transfer that would require scanning for
//! plausible targets remains open.

mod analysis;
mod arch;
mod image;
mod report;
mod rewrite;

pub use analysis::{Config, analyze, analyze_from, io_map, options};
pub use image::{BIOS_END, BOOT_SP, Byte, IO_END, Image, RAM, RAM_END, SLOTS, slot};
pub use report::{CodeSrc, Loc, Report, Stats, Truncation, UnresolvedKind};

/// Returns the BIOS vector number if the block transfers through a BIOS vector word.
#[must_use]
pub fn bios_vector(block: &relift_ir::Block) -> Option<u64> {
    match rewrite::bios(block)? {
        rewrite::Bios::Vector(address) => Some(address / 2),
        rewrite::Bios::Direct(_) => None,
    }
}
