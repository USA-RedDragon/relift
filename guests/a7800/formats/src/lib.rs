//! The Atari 7800 cartridge format: the 128-byte `.a78` header (versions 1
//! to 4) with its mapper, hardware flags, controllers and TV type, and the
//! headerless image whose mapper follows from its size. A cartridge image is
//! a plain ROM dump, so nothing here needs keys or decryption. Every test
//! builds its input with [`synth`]; no game data is involved.

pub mod cartridge;
pub mod error;
pub mod header;
pub mod synth;

pub use cartridge::{Cartridge, Layout, Source};
pub use error::{Error, Result};
pub use header::{Flags, HEADER_LEN, Header, Mapper};
