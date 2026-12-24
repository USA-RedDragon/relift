//! The Neo Geo Pocket and Pocket Color cartridge format: the header at the
//! start of the image and the flash sizes. A cartridge image is a plain
//! flash dump, so nothing here needs keys or decryption. Every test builds
//! its input with [`synth`]; no game data is involved.

pub mod error;
pub mod header;
pub mod synth;

pub use error::{Error, Result};
pub use header::{Header, Layout, License, System};
