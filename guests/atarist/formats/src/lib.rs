//! Atari ST and STE inputs that are the ST's own: the boot sector and its
//! parameter block, a read-only FAT12 view over any sector source, GEMDOS
//! executables (with their relocation), user-supplied TOS ROM headers and
//! cartridge images. [`detect`] tells the inputs apart by content. Floppy
//! image containers (`.st`, `.msa`, `.stx`) are read by the shared disk image
//! crate and give the FAT view their sectors through [`sectors::Sectors`].
//!
//! Sources: the Atari ST BIOS and GEMDOS documentation (public), with MAME's
//! BSD-3-Clause Atari ST driver used to cross-check layouts; no code is taken
//! from any emulator. Every test builds its input with [`synth`]; no software
//! images are involved.

pub mod boot;
pub mod detect;
pub mod error;
pub mod fat;
pub mod prg;
pub mod rom;
pub mod sectors;
pub mod synth;

pub use detect::{Image, Kind};
pub use error::{Error, Result};
pub use fat::Fat;
pub use prg::Program;
pub use sectors::{Geometry, Sectors, Volume};
