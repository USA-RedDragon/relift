//! The Motorola 68000 frontend: the decoder that picks an operation word's
//! template and the lifting templates generated from the m68k-sail model
//! (MIT, pinned by `cpus/m68k/gen/fetch-sail.sh`) with our overlay
//! `cpus/m68k/sail/m68000.sail` (`cpus/m68k/gen`).
//!
//! The templates cover all 65536 operation words (the words that are no
//! 68000 instruction raise the model's illegal, line-A or line-F
//! exception), exception processing as shared templates per vector, the
//! 68000's address-error rules and stacked frames, and the clocks of every
//! instruction including the operand-dependent ones (shifts, multiply,
//! divide, CHK).

mod decode;
pub mod lift;
pub mod regs;

pub use decode::{Group, decode};
pub use lift::{Encoding, GenFn, LiftError};
