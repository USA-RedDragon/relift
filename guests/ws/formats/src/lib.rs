//! The WonderSwan and WonderSwan Color cartridge format: the 16-byte footer
//! at the end of the image and the layout of the image on the cartridge
//! bus. A cartridge image is a plain ROM dump, so nothing here needs keys or
//! decryption. Every test builds its input with [`synth`]; no game data is
//! involved.

pub mod error;
pub mod footer;
pub mod synth;

pub use error::{Error, Result};
pub use footer::{Footer, Mapper, RomSize, Save};
