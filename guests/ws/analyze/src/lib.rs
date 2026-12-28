//! WonderSwan and WonderSwan Color code discovery over the lifted V30MZ
//! IR.
//!
//! Paths of abstract states (registers as constants or small sets, the
//! bank registers at ports 0xC0 to 0xC3, the bytes the path wrote, what any
//! path stored to internal RAM) run from the reset entry FFFF:0000, whose
//! far jump in the cartridge footer leads to the cartridge's code, with
//! every bank register at its power-on value 0xFF. A block is one
//! instruction at `CS << 16 | IP`; its bytes come from the ROM window the
//! 20-bit address lies in, through the window's bank register
//! ([`relift_ws_formats::Footer::bank_offset`]), so a far call after a
//! constant bank switch reaches the switched bank. A bank register with a
//! few known values splits the path per value; an unknown one is reported.
//! Every store of a known handler to the interrupt vector table (internal
//! RAM 0 to 0x3FF, offset then segment) adds a root, which runs as an
//! interrupt handler; the values written to the hardware interrupt base
//! (port 0xB0) are recorded. A conditional branch after a compare splits
//! its operand by the compare's bounds, so a jump table read with a bounded
//! index gives its targets. Code in internal RAM is lifted from the bytes
//! known to be there. A transfer with no known target goes to the stop
//! report, never guessed.

mod analysis;
mod eval;
mod image;
mod report;
use relift_discover::word as val;

pub use analysis::{Config, analyze, analyze_from, in_rom_window, io_map, options};
pub use image::{
    BANK_PORTS, BANK_RESET, Byte, IRAM_COLOR, IRAM_MONO, IVT_END, Image, LINEAR, PORT_INT_BASE,
    PORT_LINEAR, PORT_ROM0, PORT_ROM1, PORT_SRAM, RESET, ROM0, ROM1, SRAM, Window, linear, window,
};
pub use report::{CodeSrc, Loc, Report, Stats, UnresolvedKind};
pub use val::Abs;
