//! The Atari 5200 cartridge format. A cartridge image has no header: the
//! layout follows from the image size. The cartridge window is
//! `$4000-$BFFF`; a smaller ROM is mirrored up to `$BFFF`. A 16 KiB image is
//! one 16 KiB chip or two 8 KiB chips, told apart by the jump targets in its
//! code; the 40 KiB image is the bank-switched board. The BIOS is supplied by
//! the user and only its size is checked.
//!
//! Sources: public 5200 hardware documentation and the 6502 opcode map. This
//! crate only reads bytes; every test builds its input with [`synth`].

pub mod bios;
pub mod cartridge;
pub mod error;
pub mod synth;

pub use bios::{BIOS_LEN, check_bios};
pub use cartridge::{Cartridge, Chips, Kind, Layout, Source};
pub use error::{Error, Result};
