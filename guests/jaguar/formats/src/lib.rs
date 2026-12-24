//! The Atari Jaguar image formats: cartridge ROMs mapped at `$800000` with
//! the `$802000` entry convention and the optional header area, DRI ABS
//! (`$601A`/`$601B`) and COFF homebrew executables, and raw binaries with a
//! load address. The boot ROM is user supplied and never read here. Every
//! test builds its input with [`synth`]; no game data is involved.

pub mod abs;
pub mod coff;
pub mod error;
pub mod image;
pub mod synth;

pub use abs::Abs;
pub use coff::{Coff, Section};
pub use error::{Error, Result};
pub use image::{Image, Kind, Rom};
