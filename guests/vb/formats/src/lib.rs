//! The Virtual Boy cartridge format. A cartridge image is a plain dump of
//! the ROM the console maps at `0x07000000` and mirrors through to
//! `0x07FFFFFF`, so its last bytes are the ones the CPU sees at the top of
//! the address space: the reset vector at `0xFFFFFFF0`, the interrupt and
//! exception vectors from `0xFFFFFE00`, and the header right before them.
//! Nothing here needs keys or decryption. Every test builds its input with
//! [`synth`]; no game data is involved.
//!
//! Source: Planet Virtual Boy's technical documentation (the Sacred Tech
//! Scroll) and the NEC V810 user's manual, facts only.

pub mod asm;
pub mod error;
pub mod header;
pub mod synth;

pub use error::{Error, Result};
pub use header::{Header, Layout, Vector};
