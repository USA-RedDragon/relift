//! The Atari Lynx cartridge format: the 64-byte `.lnx` header, headerless
//! `.lyx` images sized by their power-of-two bank, BLL homebrew programs
//! (`.o`, `.com`) with their load address, and the location of the cartridge's
//! encrypted boot loader block.
//!
//! The first block of a Lynx cartridge is encrypted loader data that the
//! console's boot ROM decrypts. relift never decrypts it and implements none
//! of that cryptography: this crate only locates the region and reports it,
//! and a later stage replaces the boot by loading the known homebrew loader
//! layout. A cartridge image is a plain ROM dump. Every test builds its
//! input with [`synth`]; no game data is involved.

pub mod bll;
pub mod cartridge;
pub mod error;
pub mod lnx;
pub mod synth;

pub use bll::Bll;
pub use cartridge::{Cartridge, Kind, Region};
pub use error::{Error, Result};
pub use lnx::{Eeprom, Header, Rotation};
