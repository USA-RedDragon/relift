//! Pokémon Mini code discovery over the lifted S1C88 IR.
//!
//! Paths of abstract states (registers as constants or small sets, the
//! bytes the path wrote, what any path stored to RAM) run from the
//! cartridge's vector slots at `$2102 + 6n`: the reset slot with the state
//! the BIOS leaves, every other slot that is not blank as an interrupt
//! handler. Block addresses are the lifter's ([`relift_cpu_s1c88::block_of`]):
//! a logical address at or above `$8000` is placed in the bank CB holds,
//! so `LD NB,#nn` and a taken branch give the bank of a far jump, and a
//! return gives back the bank its call pushed. The BIOS (`$0000` to
//! `$0FFF`) is the runtime's HLE: a call or jump into it is recorded as a
//! boundary and returns to the caller, never followed. A conditional
//! branch after a compare splits its operand by the compare's bounds, so a
//! jump table read with a bounded index gives its targets. Code in RAM is
//! lifted from the bytes known to be there. A transfer with no known
//! target is a miss in the report ([`Report::stop_report`]), never run.

mod analysis;
mod eval;
mod image;
mod report;
mod val;

pub use analysis::{Config, analyze, analyze_from, io_map, options};
pub use eval::ROOT_STACK;
pub use image::{BIOS_END, BOOT_SP, Byte, IO_END, Image, RAM, RAM_END, SLOTS, slot};
pub use report::{CodeSrc, Loc, Report, Stats, UnresolvedKind};
pub use val::Abs;
