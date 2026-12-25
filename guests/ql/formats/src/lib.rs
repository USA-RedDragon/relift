//! Sinclair QL media formats: microdrive cartridges in the QLay image
//! layout (sector, block and data checksums, the map, the directory and
//! files), QDOS level-2 floppies (`QL5A` and `QL5B`: the map, the sector
//! translation, the directory and files), the 64-byte QDOS file header and
//! the two ways it travels off the QL (the `XTcc` trailer and the ZIP extra
//! field 0xfb4a), the QDOS job header, ROM headers with their SuperBASIC
//! procedure tables, and user-supplied system ROMs. Every one is a plain
//! dump, so nothing here needs keys or decryption. Every test builds its
//! input with [`synth`]; no game data or Sinclair ROM is involved.

pub mod error;
pub mod exe;
pub mod floppy;
pub mod header;
pub mod mdv;
pub mod synth;

pub use error::{Error, Result};
pub use exe::{Job, Proc, Rom, SystemRom};
pub use floppy::{Floppy, Group, Variant};
pub use header::{FileHeader, FileType, xtcc, zip_extra};
pub use mdv::{Entry, Mdv, Sector};
