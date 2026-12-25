//! The Hitachi SuperH frontend: the decoder and the lifter to `relift-ir`
//! over the decode table and templates generated from our own Sail model
//! `cpus/sh/sail/sh2.sail` (`cpus/sh/gen`).
//!
//! One generated decode table serves every [`Variant`]: each row carries
//! the variants whose models have the encoding, and [`decode`] filters by
//! the variant asked for. The SH-2 (SH7604) is `sh2.sail` alone; the SH-4
//! is `sh2.sail` with the `sh4.sail` overlay.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{Encoding, decode, encodings};
pub use frontend::Sh;
pub use lift::{
    CACHE, ENTRY, Entry, FPSCR_MODE, FPSCR_MODE_BITS, FPSCR_RESET, FPU_DISABLED, ILLEGAL, LDTLB,
    LiftError, Lifted, Options, PREF, SLEEP, SLOT_FPU_DISABLED, SLOT_ILLEGAL, SyncPolicy, entry,
    has_template, lift_bytes,
};

use relift_ir::Endian;

/// A SuperH core: which model files its decode table and templates come
/// from (`cpus/sh/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Variant {
    /// The SH-2 of the SH7604: `sh2.sail`.
    Sh2,
    /// The SH-4: `sh2.sail` and the `sh4.sail` overlay.
    Sh4,
}

impl Variant {
    /// The bit of the variant in a decode row's variant set.
    pub const fn bit(self) -> u8 {
        match self {
            Variant::Sh2 => 1,
            Variant::Sh4 => 2,
        }
    }

    /// The byte order of its data and instruction words by default: the
    /// SH-2 is big-endian; the SH-4 (in the machines relift targets) is
    /// little-endian.
    pub const fn endian(self) -> Endian {
        match self {
            Variant::Sh2 => Endian::Big,
            Variant::Sh4 => Endian::Little,
        }
    }
}
