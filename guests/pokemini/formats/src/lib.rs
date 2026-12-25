//! The Pokémon Mini cartridge format: a `.min` image is a flat dump of the
//! cartridge ROM, with the header at `$2100` and the bus map that places
//! it. Nothing here needs keys or decryption. Every test builds its input
//! with [`synth`]; no game data is involved.

pub mod error;
pub mod header;
pub mod map;
pub mod synth;

pub use error::{Error, Result};
pub use header::{Header, Marker, Vector};
pub use map::{Layout, Region};
