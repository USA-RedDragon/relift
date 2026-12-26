//! The WonderSwan NEC V30MZ frontend and native NEC V30 lifter, with
//! separate templates generated from the shared 16-bit x86 Sail model
//! and the corresponding overlay under `cpus/x86/v30mz/sail`.
//!
//! [`lift_bytes`] and [`V30mz`] select the WonderSwan CPU. Use
//! [`lift_bytes_for`] with [`Profile::V30`] for native V30 instructions,
//! including the NEC `0F` page and carry-repeat prefixes. This does not
//! implement V20-specific quirks, 8080 emulation, or a PC-98 machine ABI.

mod decode;
mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Group, MAX_PREFIXES, Prefix, Profile, decode, is_prefix};
pub use frontend::V30mz;
pub use lift::{
    BUS, ENTRY, HALF, HALT, LiftError, Lifted, Options, PORT, PORTS, SyncPolicy, has_template,
    lift_bytes, lift_bytes_for,
};
