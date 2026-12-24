//! The Atari 2600 cartridge format. A cartridge image has no header: the
//! bankswitch scheme comes from the image size and from static evidence in
//! its bytes (reads and writes of the hotspot addresses a scheme switches
//! banks with, the RAM write port of a Superchip, the stores of a 3F or 3E
//! cartridge). The result names the scheme, the bank count, the RAM, and says
//! whether the choice is ambiguous and why; an explicit override replaces it.
//!
//! Sources: the public bankswitching documentation (AtariAge, Kevin Horton's
//! notes) and the 6502 opcode map. Schemes are named here and modelled by the
//! runtime; this crate only reads bytes. Every test builds its input with
//! [`synth`]; no game data is involved.

pub mod cartridge;
pub mod detect;
pub mod error;
pub mod evidence;
pub mod scheme;
pub mod synth;

pub use cartridge::{Cartridge, Decision, Source};
pub use error::{Error, Result};
pub use evidence::Evidence;
pub use scheme::{Choice, Scheme};
