//! Neo Geo Pocket code discovery over the lifted TLCS-900/H IR.
//!
//! Paths of abstract states (registers as constants or small sets, the
//! bytes the path wrote, what any path stored to work RAM) run from the
//! cartridge's entry with the state the BIOS leaves. Every store of a
//! known address to a user interrupt vector (0x6FB8 to 0x6FFF) adds a root,
//! which runs as an interrupt handler. Transfers into the BIOS area (the
//! system call table, the BIOS vectors, `SWI`) are exits to the runtime's C
//! and return to the caller. A conditional branch after a compare splits
//! its operand by the compare's bounds, so a jump table read with a bounded
//! index gives its targets. Code in work RAM is lifted from the bytes known
//! to be there. A transfer with no known target is reported, never run.

mod analysis;
mod eval;
mod image;
mod report;
use relift_discover::word as val;

pub use analysis::{Config, analyze, analyze_from, io_map, options};
pub use image::{
    BIOS, CART0, CART1, CHIP, Image, RAM, RAM_END, SYSCALL_TABLE, USER_VECTORS, VECTOR_TABLE,
    syscall, vector,
};
pub use report::{CodeSrc, Loc, Report, Stats, UnresolvedKind};
pub use val::Abs;
