//! The Magnavox Odyssey 2 / Philips Videopac cartridge format. An image has
//! no header: the board comes from the image size, and an explicit override
//! replaces it. The 8048 reads the cartridge through two 1 KiB windows of its
//! program space (`0x0400-0x07FF` and `0x0C00-0x0FFF`, the second with A10
//! set), and the boards differ in how the rest of the image is paged in.
//!
//! Sources: the public Videopac and Odyssey 2 hardware notes, and the board
//! list of MAME's `bus/odyssey2` (BSD-3-Clause, facts only). Boards are named
//! here and modelled by the runtime; this crate only reads bytes. Every test
//! builds its input with [`synth`]; no game data is involved.

pub mod bios;
pub mod board;
pub mod cartridge;
pub mod charset;
pub mod error;
pub mod synth;

pub use bios::Bios;
pub use board::Board;
pub use cartridge::{Cartridge, Decision, Source};
pub use charset::Charset;
pub use error::{Error, Result};
