//! The Intel MCS-48 (8048, 8049, 8035, 8039) frontend: the decoder that
//! picks an instruction's template and the lifter to `relift-ir` over the
//! templates generated from our own Sail model `cpus/mcs48/sail/mcs48.sail`
//! (`cpus/mcs48/gen`).
//!
//! The templates cover every defined opcode (230 of 256; the others fail
//! to lift) and the external and timer interrupt entries, with the timer
//! prescaler, the machine cycle of every bus access and the internal RAM
//! size of the family member.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, decode};
pub use frontend::Mcs48;
pub use lift::{
    ENTRY, Entry, LiftError, Lifted, Options, Ram, SyncPolicy, has_template, lift_bytes,
};
