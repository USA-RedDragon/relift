//! The Fairchild F8 frontend (3850 CPU with the program and data counters
//! of a 3851 PSU or 3853 SMI): the decoder that picks an instruction's
//! template and the lifter to `relift-ir` over the templates generated
//! from our own Sail model `cpus/f8/sail/f8.sail` (`cpus/f8/gen`).
//!
//! The templates cover every defined opcode (242 of 256; the others fail
//! to lift) and the vectored interrupt entry, with the clock of every
//! memory, scratchpad and port access.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, decode};
pub use frontend::F8;
pub use lift::{
    ENTRY, Entry, LiftError, Lifted, Options, SyncPolicy, has_template, lift_bytes, privileged,
};
