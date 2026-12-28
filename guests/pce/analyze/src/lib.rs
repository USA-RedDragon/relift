//! PC Engine and SuperGrafx code discovery over the lifted HuC6280 IR.
//!
//! The HuC6280 sees eight 8 KiB logical pages, each mapped by one of the
//! MPRs to a bank of the 21-bit physical space. Paths of abstract states
//! (registers as constants or small sets, the eight MPRs among them, the
//! SF2 window, the work RAM bytes the path wrote and what any path stored)
//! run from the RESET entry, which maps bank 0 at `$E000`; every other MPR
//! starts unknown and becomes known through `TAM` of a known A. An
//! instruction's identity is its physical address; the report keeps the
//! logical address it runs at and every MPR context it was reached with.
//! The interrupt entries (IRQ1, TIMER, IRQ2 and NMI) run with each MPR
//! context a path reached with I clear, and read their vectors through
//! MPR7. A computed jump through a ROM table is split by the values of its
//! index register, which a compare and branch before it bound. Code in
//! work RAM is lifted from the bytes known to be there. A fetch from a page
//! whose MPR is not known, a computed transfer with no known target and
//! code in RAM whose bytes are not known are reported, never guessed.

mod analysis;
mod eval;
mod image;
mod report;
use relift_discover::word as val;

pub use analysis::{Config, analyze, io_map, io_map_for, options, options_for};
pub use eval::{Frame, Mprs, State};
pub use image::{BANK, Byte, Image, PHYS, RAM, SF2_REG};
pub use report::{CodeSrc, FORMS_MAX, Insn, Loc, Report, Site, Stats, UnresolvedKind, Vector};
pub use val::Abs;
