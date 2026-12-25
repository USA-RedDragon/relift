//! The Epson S1C88 frontend (the core of the Pokemon Mini): the decoder
//! that picks an instruction's template and the lifter to `relift-ir` over
//! the templates generated from our own Sail model
//! `cpus/s1c88/sail/s1c88.sail` (`cpus/s1c88/gen`).
//!
//! The templates cover every defined opcode of the base, 0xCE and 0xCF
//! pages and the 128 exception entries, with the code banks, the page
//! registers and the clock of every bus access.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, decode, page};
pub use frontend::S1c88;
pub use lift::{
    BANK0, ENTRIES, ENTRY, HALF, HALT, LEVEL, LiftError, Lifted, Options, SLEEP, SyncPolicy,
    block_of, has_template, lift_bytes, logical, physical,
};
