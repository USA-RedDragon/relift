//! The Fairchild Channel F cartridge format. An image has no header: it is
//! the cartridge's ROM from address `0x0800` upward, and the board comes from
//! the image size, with an explicit override for the boards the size cannot
//! tell apart. The console's two 1 KiB PSU ROMs at `0x0000-0x07FF` are the
//! BIOS, supplied by the user and checked here for size only.
//!
//! Sources: the public Channel F hardware notes (Sean Riddle's documents)
//! and the board list of MAME's `bus/chanf` (BSD-3-Clause, facts only).
//! Boards are named here and modelled by the runtime; this crate only reads
//! bytes. Every test builds its input with [`synth`]; no game data is
//! involved.

pub mod bios;
pub mod board;
pub mod cartridge;
pub mod error;
pub mod synth;

pub use bios::Bios;
pub use board::Board;
pub use cartridge::{Cartridge, Decision, Source};
pub use error::{Error, Result};
