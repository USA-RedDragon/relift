//! Floppy and hard disk image formats, read into one track and sector model
//! for every guest that boots from a disk: D88 and D77, FDI, HDM, NFD r0 and
//! r1, 2D, DIM, XDF and raw IMG floppies, CPCEMU DSK and Extended DSK
//! ([`edsk`], own code), the Atari ST's ST, MSA and Pasti STX ([`st`], [`msa`],
//! [`stx`], own code), and HDI, NHD, THD and raw flat hard disks. A floppy
//! parses into tracks of sectors with the C/H/R/N ID, density, deleted mark
//! and status of every sector, and what other formats record beyond that
//! ([`d88::SectorExtra`], [`d88::TrackExtra`]); a hard disk parses into a
//! geometry and its sectors. Both write back to the bytes they came from.
//! [`tracks`] writes and reads the runtime's RLFLOPPY file from any floppy.
//!
//! The crate reads and writes bytes only: no drive, no controller, no
//! filesystem and no guest. Malformed input gives an error, never a panic.
//!
//! The parsers are ported from the neetan emulator
//! (<https://github.com/neetandev/neetan>, commit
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
pub mod msa;
pub mod nfd;
pub mod nhd;
pub mod raw;
pub mod st;
pub mod stx;
pub mod synth;
pub mod thd;
pub mod tracks;
pub mod two_d;
pub mod xdf;

pub use d88::{D88Disk, D88Error, D88MediaType, D88Sector, SectorDefect, SectorExtra, TrackExtra};
pub use disk::{HddFormat, HddGeometry, HddImage, load_hdd_image};
pub use edsk::{Edsk, EdskError, EdskSector, EdskTrack};
pub use error::{FloppyError, HddError};
pub use floppy::{
    FLOPPY_EXTENSIONS, FddType, FloppyFormat, FloppyImage, detect_floppy_format, load_floppy_image,
    load_floppy_images,
};
pub use geometry::FloppyGeometry;
pub use image::{Image, ImageError, ImageKind, detect_image, load_image};
pub use msa::MsaExtra;
pub use nfd::{NfdExtra, NfdRevision};
pub use stx::{Stx, StxError, StxSector, StxTrack};
pub use tracks::{DecodedSector, Tracks, TracksError, decode_cells};
