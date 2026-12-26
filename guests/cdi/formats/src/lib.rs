//! Readers for Philips CD-i formats: Green Book sectors, the disc label,
//! the path table and directory records over raw 2352, stripped 2336 and
//! cooked 2048-byte images, and OS-9/68K modules with their header parity
//! and CRC checks. Bytes only; no game data is embedded.

pub mod error;
pub mod image;
pub mod module;
pub mod synth;
pub mod volume;

pub use error::{Error, Result};
pub use image::{Image, SectorLayout, SectorView, Verify};
pub use module::{Module, ModuleType, Modules, crc24};
pub use volume::{Entry, Label, PathEntry, Volume};
