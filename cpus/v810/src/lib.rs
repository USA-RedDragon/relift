//! The NEC V810 frontend: the decoder and the lifter to `relift-ir` over
//! the decode table and templates generated from our own Sail model
//! `cpus/v810/sail/v810.sail` (`cpus/v810/gen`).
//!
//! One generated decode table serves every [`Variant`]: each row carries
//! the variants whose models have the encoding, and [`decode`] filters by
//! the variant asked for. The V810 (uPD70732, the PC-FX's CPU) is
//! `v810.sail` alone; the Virtual Boy's NVC is `v810.sail` with the
//! `nvc.sail` overlay (CLI, SEI, XB, XH, REV, MPYHW).

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{Encoding, decode, encodings};
pub use frontend::V810;
pub use lift::{
    Bus, CACHE, ENTRY, Entry, FATAL_STOP, FETCH, HALT, ILLEGAL, IN, IoSpace, LiftError, Lifted,
    OUT, Options, SyncPolicy, entry, has_template, lift_bytes,
};

/// A V810 core: which model files its decode table and templates come
/// from (`cpus/v810/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Variant {
    /// The V810 (uPD70732): `v810.sail`.
    V810,
    /// The Nintendo NVC of the Virtual Boy: `v810.sail` and the `nvc.sail`
    /// overlay.
    Nvc,
}

impl Variant {
    /// The bit of the variant in a decode row's variant set.
    pub const fn bit(self) -> u8 {
        match self {
            Variant::V810 => 1,
            Variant::Nvc => 2,
        }
    }

    /// The value of PIR after reset: the V810 family's `0x8100`, the NVC's
    /// `0x5346`.
    pub const fn pir(self) -> u32 {
        match self {
            Variant::V810 => 0x8100,
            Variant::Nvc => 0x5346,
        }
    }
}
