//! Virtual Boy code discovery over the lifted V810 (NVC) IR.
//!
//! Paths of abstract states (registers as constants or small sets, the
//! bytes the path stored at known addresses, the calls it made) run from
//! the reset vector at `0xFFFFFFF0` and from every other vector slot, which
//! runs as an interrupt or exception handler. Code is found at the address
//! the CPU fetches it from, in the ROM window at `0x07000000` or any mirror
//! of it (the top of the address space included). A conditional branch
//! after a compare with a constant bounds the compared register on each
//! side, so a jump table read with a bounded index gives its targets. A
//! transfer with no known target, or to memory that holds no ROM, is
//! reported, never run.

mod analysis;
mod eval;
mod image;
mod report;
mod val;

pub use analysis::{Config, analyze, analyze_from, options};
pub use image::{
    Image, RESET, ROM, ROM_WINDOW, ROOT_STACK, VRAM_PLAIN, WRAM, WRAM_SIZE, io_map, vector_roots,
};
pub use report::{Report, Stats, UnresolvedKind};
pub use val::Abs;
