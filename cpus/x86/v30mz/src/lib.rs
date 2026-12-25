//! The NEC V30MZ frontend (the WonderSwan CPU): the decoder that takes an
//! instruction's prefixes and opcode byte and the lifter to `relift-ir`
//! over the templates generated from our own Sail model
//! `cpus/x86/v30mz/sail/v30mz.sail` (`cpus/x86/v30mz/gen`).
//!
//! The templates cover every one-byte opcode and the 256 interrupt entries,
//! with the segment registers, the 20-bit bus, the separate port space and
//! the clock of every bus access.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, MAX_PREFIXES, Prefix, decode, is_prefix};
pub use frontend::V30mz;
pub use lift::{
    BUS, ENTRY, HALF, HALT, LiftError, Lifted, Options, PORT, PORTS, SyncPolicy, has_template,
    lift_bytes,
};
