//! The TLCS-900/H frontend: the decoder that picks an instruction's template
//! and the lifter to `relift-ir` over the templates generated from our own
//! Sail model `cpus/tlcs900h/sail/tlcs900h.sail` (`cpus/tlcs900h/gen`).
//!
//! The templates cover every opcode of every page (base, source memory,
//! register and destination memory, by operand size) and the 64 interrupt
//! entries, with the register banks, the clock of every bus access and the
//! width of every access.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, decode, page};
pub use frontend::Tlcs900h;
pub use lift::{
    ACCESS, ENTRIES, ENTRY, FETCH, FLUSH, HALF, HALT, IFF, INVALIDATE, LiftError, Lifted, Options,
    SPEND, SyncPolicy, has_template, lift_bytes,
};
