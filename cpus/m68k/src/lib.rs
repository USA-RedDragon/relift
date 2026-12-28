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
//!
//! [`M68k`] is the [`relift_guest::Frontend`] over them: one instruction
//! per block, every data access an `IoLoad` or `IoStore` at its clock,
//! exception sites as guards whose slow path is the block that takes the
//! exception, and entry blocks for the interrupts and the exceptions the
//! runtime raises ([`lift`]).

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

/// True if the instruction is an immediate `BTST` of exactly `bit` in the
/// byte at the given 24-bit absolute bus address.
#[must_use]
pub fn absolute_byte_test(bytes: &[u8], address: u32, bit: u8) -> bool {
    let [0x08, 0x39, 0, n, _, a, b, c, ..] = bytes else {
        return false;
    };
    *n == bit && u32::from_be_bytes([0, *a, *b, *c]) == address
}

pub use decode::{Group, decode};
pub use frontend::M68k;
pub use lift::{
    ENTRY, Encoding, GenFn, HALT, LiftError, Lifted, Options, RESET, STOP, SyncPolicy, TAS,
    Variant, autovector, entry, lift_bytes, site_addr, xsite_addr,
};
