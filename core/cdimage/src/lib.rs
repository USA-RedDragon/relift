//! Read-only CD images, sector addressing, track tables and ISO 9660 volumes.
//! CUE and CloneCD descriptors use a common map of tracks to stored sectors.

pub mod ccd;
pub mod cue;
pub mod disc;
pub mod error;
pub mod iso9660;
pub mod msf;
pub mod sector;
pub mod storage;
pub mod subq;

pub use ccd::CcdSheet;
pub use cue::{CueSheet, Mode};
pub use disc::{Disc, ImageFormat, SectorReader, Track, TrackKind};
pub use error::{Error, Result};
pub use iso9660::{Entry, Volume};
pub use msf::Msf;
pub use sector::{RawHeader, SectorMode};
pub use storage::{FileStorage, Memory, Storage};
pub use subq::SubQ;
