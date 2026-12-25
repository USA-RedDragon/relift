//! The SNES / Super Famicom cartridge format: the optional 512-byte copier
//! header, the internal header at `$7FC0`, `$FFC0` or `$40FFC0` of the ROM
//! (found by scoring each location), the extended header, the chipset and
//! region it names, the checksum over a mirrored image, and the CPU address
//! map of each board with its save RAM. Enhancement chip firmware is never
//! part of a cartridge image and is not read here. Every test builds its
//! input with [`synth`]; no game data is involved.

pub mod error;
pub mod header;
pub mod map;
pub mod synth;

pub use error::{Error, Result};
pub use header::{
    COPIER_LEN, Cart, Chip, Extended, Header, Layout, Options, Region, Vectors, checksum,
};
pub use map::{Kind, Map, Target, mirror};
