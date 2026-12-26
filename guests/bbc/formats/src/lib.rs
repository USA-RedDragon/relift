//! BBC Micro media formats: the SSD and DSD disc images with the Acorn DFS
//! catalogue (and Watford DFS's second catalogue of 31 more files), the UEF
//! tape image (plain or gzip) and the CFS files its tape blocks carry, and the
//! header of a sideways ROM image. Every one of them is a plain dump, so
//! nothing here needs keys or decryption. Every test builds its input with
//! [`synth`]; no game data or Acorn ROM is involved.

pub mod catalogue;
pub mod cfs;
pub mod disc;
pub mod error;
pub mod rlfloppy;
pub mod rom;
pub mod synth;
pub mod uef;

pub use catalogue::{Boot, Catalogue, Entry};
pub use cfs::{Block, TapeFile};
pub use disc::{Disc, Sides};
pub use error::{Error, Result};
pub use rlfloppy::{from_rlfloppy, to_rlfloppy};
pub use rom::{Cpu, RomHeader};
pub use uef::{Chunk, Machine, Uef};

/// CRC-16 as the cassette filing system computes it over a block header and
/// its data: polynomial 0x1021, initial value 0, most significant bit first.
#[must_use]
pub fn crc16(bytes: &[u8]) -> u16 {
    let mut crc: u16 = 0;
    for &b in bytes {
        crc ^= u16::from(b) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 {
                (crc << 1) ^ 0x1021
            } else {
                crc << 1
            };
        }
    }
    crc
}
