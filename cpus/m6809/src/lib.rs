//! The Motorola MC6809 frontend: the decoder that picks an instruction's
//! template and the lifter to `relift-ir` over the templates generated from
//! our own Sail model `cpus/m6809/sail/m6809.sail` (`cpus/m6809/gen`).
//!
//! The templates cover the opcodes of page 0 (the undocumented ones as the
//! MAME core records them), with every bus cycle of each instruction, the
//! dummy reads and the idle cycles included, at its cycle.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, decode};
pub use frontend::M6809;
pub use lift::{
    ENTRY, Entry, HALF, LiftError, Lifted, OTHER, Options, SyncPolicy, WAIT_CWAI, WAIT_SYNC,
    has_template, lift_bytes,
};
