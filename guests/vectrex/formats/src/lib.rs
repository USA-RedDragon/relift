//! The Vectrex cartridge format. A cartridge image is a plain dump of the
//! bytes the console sees from address 0: a header the system ROM's executive
//! reads (the copyright string starting `g GCE`, ended by 0x80; a big-endian
//! pointer to the title music; one or more title lines, each a height, a
//! width, a relative Y and X and text ended by 0x80; a 0 byte), followed by
//! the code, which the executive enters right after the header.
//!
//! Images of up to 32 KiB are mapped at 0x0000-0x7FFF. A 64 KiB image is two
//! 32 KiB banks switched by the VIA's PB6 line. The system ROM is never
//! shipped: when the user supplies one, [`SystemRom`] checks its size and
//! vectors.
//!
//! Sources: the public Vectrex programming notes (the header layout the
//! executive reads, the memory map) and the MC6809 vector table; facts only.
//! Every test builds its input with [`synth`]; no game data is involved.

pub mod cartridge;
pub mod error;
pub mod header;
pub mod rom;
pub mod synth;

pub use cartridge::{Banking, Cartridge};
pub use error::{Error, Result};
pub use header::{Header, TitleLine};
pub use rom::SystemRom;
