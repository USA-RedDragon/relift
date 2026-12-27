//! Virtual Boy code discovery over the lifted V810 (NVC) IR.
//!
//! Paths of abstract states (registers as constants or small sets, the
//! bytes the path stored at known addresses, the calls it made) run from
//! the reset vector at `0xFFFFFFF0` and from every other vector slot, which
//! runs as an interrupt or exception handler. Code is found at the address
//! the CPU fetches it from, in the ROM window at `0x07000000` or any mirror
//! of it (the top of the address space included). An unsigned lower
//! arm following CMP imm5 bounds the compared register while carry and
//! the operand still hold. Unmasked handler writes invalidate RAM at sync. A
//! transfer with no known target, or to memory that holds no ROM, is
//! reported, never run.

mod analysis;
mod image;
mod report;

pub use analysis::{Config, analyze, analyze_from, options};
pub use image::{
    Image, RESET, ROM, ROM_WINDOW, ROOT_STACK, VRAM_PLAIN, WRAM, WRAM_SIZE, io_map, vector_roots,
};
pub use report::{Report, Stats, UnresolvedKind};
