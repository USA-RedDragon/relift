//! SPU (Cell Broadband Engine Synergistic Processor Unit) decoder and
//! lifter to `relift-ir`, generated from relift's Sail model of the SPU ISA
//! (`cpus/spu/sail`). This is the memory, constant-formation, integer,
//! logical, shift and rotate subset; compares, branches, halts, hints,
//! floating point, control and channel instructions come next
//! (`.work/design/ps3-guest.md`).

pub mod decode;
pub mod fpcore;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Encoding, decode};
pub use lift::{LiftError, Lifted, lift, lift_word};

/// The local store size of a PS3's SPU (LSLR + 1).
pub const LS_SIZE: u32 = 0x4_0000;
