//! The Sharp X68000 media formats: floppy images (raw XDF/HDM/2HD, DIM, D88)
//! behind one sector view, hard disks (HDF, HDS with the `X68K` partition
//! table), the Human68k file system (FAT12 and FAT16, 18+3 names, read only),
//! HU `.X` executables with their relocation, `.R` images, ROM roles by size
//! and the boot record entry. Only decrypted, plain images are read; no ROM
//! is embedded.
//!
//! Sources: MAME's `dim_dsk.cpp` and `d88_dsk.cpp` (BSD-3-Clause), Fuman68k
//! (MIT) and the `scsitools` project (MIT), facts only; the code is written
//! here. Every test builds its input with [`synth`]; no game data is involved.

pub mod error;
pub mod exe;
pub mod floppy;
pub mod hdd;
pub mod human68k;
pub mod roles;
pub mod synth;

pub use error::{Error, Result};
pub use exe::{Loaded, RFile, XFile};
pub use floppy::{Container, Floppy, Geometry, Media};
pub use hdd::{HardDisk, Partition};
pub use human68k::{Bpb, Entry, Volume};
pub use roles::{Boot, RomRole};
