//! Floppy and hard disk image formats shared by the Japanese home computers
//! (PC-98, FM Towns, X68000, MSX and kin): D88 and D77, FDI, HDM, NFD r0 and
//! r1, 2D, DIM, XDF and raw IMG floppies, CPCEMU DSK and Extended DSK
//! (Amstrad CPC and ZX Spectrum +3, own code: [`edsk`]), and HDI, NHD, THD and raw flat hard
//! disks. A floppy parses into a track and sector model with the C/H/R/N ID,
//! density, deleted mark and status of every sector; a hard disk parses into a
//! geometry and its sectors. Both write back to the bytes they came from.
//!
//! The crate reads and writes bytes only: no drive, no controller, no
//! filesystem and no guest. Malformed input gives an error, never a panic.
//!
//! The parsers are ported from the neetan emulator
//! (<https://github.com/neetan-project/neetan>, commit
//! 80bbb99d997264f2fa86ae7d5e5bbf673aa774e4, BSD-3-Clause, copyright neetan
//! developer team; the licence text is `NOTICE-neetan` next to this crate's
//! manifest). The device, backend and FAT formatting layers are not ported.
//! Every test builds its input with [`synth`]; no retail data is involved.

pub mod at_flat;
pub mod d88;
pub mod dim;
pub mod disk;
pub mod edsk;
pub mod error;
pub mod fdi;
pub mod floppy;
pub mod geometry;
pub mod hdi;
pub mod hdm;
pub mod image;
pub mod img;
pub mod nfd;
pub mod nhd;
pub mod raw;
pub mod synth;
pub mod thd;
pub mod two_d;
pub mod xdf;

pub use d88::{D88Disk, D88Error, D88MediaType, D88Sector, SectorDefect};
pub use disk::{HddFormat, HddGeometry, HddImage, load_hdd_image};
pub use edsk::{Edsk, EdskError, EdskSector, EdskTrack};
pub use error::{FloppyError, HddError};
pub use floppy::{
    FLOPPY_EXTENSIONS, FddType, FloppyFormat, FloppyImage, detect_floppy_format, load_floppy_image,
    load_floppy_images,
};
pub use geometry::FloppyGeometry;
pub use image::{Image, ImageError, ImageKind, detect_image, load_image};
pub use nfd::{NfdExtra, NfdRevision};
