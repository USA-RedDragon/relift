//! The Watara Supervision cartridge format. An image has no header: it is
//! a whole number of 16 KiB banks (or a smaller power of two that mirrors).
//! The 65C02 sees one switchable bank at `0x8000-0xBFFF`, picked by the bank
//! bits of the system control register, and the image's last bank fixed at
//! `0xC000-0xFFFF`, where the vectors are. The console has no BIOS.
//!
//! Sources: the public Supervision hardware notes (facts only). The banking
//! is modelled by the runtime; this crate only reads bytes. Every test builds
//! its input with [`synth`]; no game data is involved.

pub mod cartridge;
pub mod error;
pub mod synth;

pub use cartridge::{BANK, Cartridge, Vectors};
pub use error::{Error, Result};
