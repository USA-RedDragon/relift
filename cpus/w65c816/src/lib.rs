//! The WDC 65C816 frontend: the decoder that picks an instruction's
//! template and the lifter to `relift-ir` over the templates generated from
//! our own Sail model `cpus/w65c816/sail/w65c816.sail`
//! (`cpus/w65c816/gen`).
//!
//! The templates cover all 256 opcodes in each of the five template sets
//! (emulation mode, and native mode with each width of M and X) and the
//! IRQ, NMI, ABORT and RESET entries, with every bus cycle of each
//! instruction, the internal ones included, in order.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, Mode, decode};
pub use frontend::W65c816;
pub use lift::{
    CYCLE, ENTRY, Entry, IDLE, LiftError, Lifted, MODE_SET, MODE_SHIFT, Options, STP, SyncPolicy,
    WAI, block_addr, lift_bytes, mode_field,
};
