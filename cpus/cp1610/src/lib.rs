//! The General Instrument CP1610 frontend: the decoder that picks an
//! instruction's template and the lifter to `relift-ir` over the templates
//! generated from our own Sail model `cpus/cp1610/sail/cp1610.sail`
//! (`cpus/cp1610/gen`).
//!
//! Addresses are word addresses: the CP1610 bus moves 16-bit words and
//! instructions are 10-bit words (decles). The templates cover every decle,
//! the forms after SDBD, the jumps and the interrupt and reset entries, with
//! every bus cycle at its cycle, and record which instructions an interrupt
//! may not follow.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, decode};
pub use frontend::Cp1610;
pub use lift::{
    BEXT, DBD, ENTRY, Entry, HLT, LiftError, Lifted, Options, SIN, SyncPolicy, TCI, interruptible,
    lift_words,
};
