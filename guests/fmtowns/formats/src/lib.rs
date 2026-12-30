//! The Fujitsu FM Towns disc format: CUE/BIN, ISO and CloneCD (CCD, IMG,
//! SUB) readers with the track table, MSF addressing, user and raw sector
//! reads, a CD-DA sample reader and the Q channel; the IPL boot sector
//! with its `IPL4` signature; the ISO 9660 tree; and the headers of DOS MZ,
//! Phar Lap MP and P3 executables with an inventory of a disc.
//!
//! Sources: ECMA-119 and ECMA-130 for the disc, the CloneCD control file as
//! written by common ripping tools, the boot searches of Tsugaru (BSD-3-Clause)
//! and neetan (BSD-3-Clause) for the IPL, and Open Watcom's `exephar.h` for
//! the Phar Lap headers; each is read as facts. Floppy images are not read
//! here; `relift-diskimg` provides them. Every test builds
//! its input with [`synth`]; no game data is involved.

pub mod exe;
pub mod inventory;
pub mod ipl;
pub mod synth;

pub use ccd::CcdSheet;
pub use cue::{CueSheet, Mode};
pub use disc::{Disc, ImageFormat, SectorReader, Track, TrackKind};
pub use error::{Error, Result};
pub use exe::{Executable, MpHeader, MzHeader, P3Header};
pub use inventory::{Class, Item};
pub use ipl::Ipl;
pub use iso9660::{Entry, Volume};
pub use msf::Msf;
pub use relift_cdimage::{ccd, cue, disc, error, iso9660, msf, sector, storage, subq};
pub use sector::{RawHeader, SectorMode};
pub use storage::{FileStorage, Memory, Storage};
pub use subq::SubQ;
