//! The Sony SPC700 frontend (the SNES sound CPU): the decoder that picks an
//! instruction's template and the lifter to `relift-ir` over the templates
//! generated from our own Sail model `cpus/spc700/sail/spc700.sail`
//! (`cpus/spc700/gen`).
//!
//! The templates cover all 256 opcodes, with every bus cycle of each
//! instruction in order: the instruction's own bytes, the dummy read of
//! the byte after a one-byte opcode, the data cycles and the internal
//! cycles.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, decode};
pub use frontend::Spc700;
pub use lift::{IDLE, LiftError, Lifted, Options, SLEEP, STOP, SyncPolicy, lift_bytes};
