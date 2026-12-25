//! The Commodore 64 media formats: program files (PRG and the PC64 P00
//! wrapper), tape containers (T64) and raw tapes (TAP), 1541 disk images as
//! sectors (D64) and as GCR tracks (G64), and cartridge images (CRT). All of
//! them are plain dumps, so nothing here needs keys or decryption. Every
//! test builds its input with [`synth`]; no program or disk of anyone else
//! is involved. The layouts follow the public format descriptions (the
//! emulator file format chapter of the VICE manual and the CRT document of
//! Peter Schepers), read for facts only.

pub mod crt;
pub mod d64;
pub mod detect;
pub mod error;
pub mod g64;
pub mod gcr;
pub mod petscii;
pub mod prg;
pub mod synth;
pub mod t64;
pub mod tap;

pub use crt::{Cartridge, Chip, ChipKind, Hardware, Mode};
pub use d64::{D64, DirEntry, FileType, Geometry};
pub use detect::{Image, Kind};
pub use error::{Error, Result};
pub use g64::G64;
pub use prg::{P00, Prg};
pub use t64::T64;
pub use tap::Tap;
