//! The Sega Saturn disc format: ISO, BIN/CUE and raw sector readers with
//! the track table and the CD block's table of contents, the IP.BIN system
//! area header with the 1st read address, and the ISO 9660 file tree with
//! the 1st read file.
//!
//! Sources: the Saturn disc format standards sheet (ST-040), the boot
//! system documents and ECMA-119. CHD is not read. The security code and
//! area codes are located by offset and size only. A disc image is a plain
//! dump, so nothing here needs keys. Every test builds its input with
//! [`synth`]; no game data is involved.
//!
//! No crate for CD images exists in the workspace to share: the PlayStation
//! importer keeps a private boot-file reader inside `relift`.

pub mod cue;
pub mod disc;
pub mod error;
pub mod ip;
pub mod iso9660;
pub mod storage;
pub mod synth;

pub use cue::{CueSheet, Mode};
pub use disc::{Disc, SectorReader, Toc, Track, TrackKind};
pub use error::{Error, Result};
pub use ip::Header;
pub use iso9660::{Entry, Volume};
pub use storage::{FileStorage, Memory, Storage};
