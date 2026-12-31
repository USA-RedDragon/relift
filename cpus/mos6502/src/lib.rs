//! The MOS 6502 family frontend (NMOS 6502, 6510, 65SC02, Synertek, Rockwell and
//! WDC 65C02, HuC6280): the decoder that picks an instruction's
//! template and the lifter to `relift-ir` over the templates generated from
//! our own Sail model `cpus/mos6502/sail/mos6502.sail` (`cpus/mos6502/gen`).
//!
//! The templates cover all 256 opcodes (the undocumented ones included;
//! JAM stops through the per-CPU layer) and the IRQ, NMI and RESET
//! entries, with every bus cycle of each instruction, the dummy reads and
//! the first write of a read-modify-write included, at its cycle.

mod decode;
pub mod dispatch;
mod frontend;
pub mod lift;
pub mod regs;
mod variant;

pub use decode::{DecodeError, Group, decode};
pub use frontend::Mos6502;
pub use lift::{
    ENTRY, Entry, HALF, JAM, LiftError, Lifted, MAX_PATH, Options, POLL, STP, SyncPolicy, WAI,
    has_live, lift_bytes, lift_bytes_live, matched_bytes, path_addr,
};
pub use variant::Variant;
