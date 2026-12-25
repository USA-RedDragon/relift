//! Intellivision cartridge formats. Three containers carry the same thing,
//! 16-bit words placed in the CP1610's address map plus the attributes of
//! the cartridge's memory and the peripherals it wants:
//!
//! - BIN (`.bin`, `.int`, `.itv`): big-endian words with no header. A CFG
//!   file beside it gives the map (`[mapping]` with `PAGE` for Mattel page
//!   flipping, `[preload]`, `[memattr]`, `[bankswitch]`) and the CFGVARs
//!   (`[vars]`: `ecs`, `voice`, the compat fields, JLP, metadata). Without a
//!   CFG the image takes relift's default map and the result says so.
//! - Intellicart `.ROM` (and the CC3 variant): segments with CRC-16 checks,
//!   the access and fine address restriction tables, and appended metadata
//!   tags.
//! - LUIGI (`.luigi`, the LTO Flash format): a checksummed header with the
//!   feature flags, the mapping, permission and page flipping tables, packed
//!   data hunks and metadata. Encrypted LUIGI files are refused: relift reads
//!   decrypted inputs only.
//!
//! Sources: the Intellicart manual (Chad Schell, 2000), the LUIGI V1.0
//! specification (Left Turn Only, 6-Jul-2019) and the ROM metadata tag draft
//! v0.13 (Joseph Zbiciak), facts only. Every test builds its input with
//! [`synth`]; no game data is involved.

pub mod bin;
pub mod cartridge;
pub mod cfg;
pub mod crc;
pub mod error;
pub mod luigi;
pub mod map;
pub mod rom;
pub mod synth;

pub use cartridge::{Cartridge, Format};
pub use error::{Error, Result};
pub use map::{Compat, Features, MemAttr, MemKind, Preload, Range, Segment};
