//! The PC-FX disc format: ISO (cooked), BIN/CUE and raw sector readers
//! with the track table and the drive's table of contents, and the boot
//! record the firmware loads the program from. A PC-FX disc has no file
//! system the firmware reads; the boot track is the first data track that
//! starts with `PC-FX:Hu_CD-ROM`, often after an audio track 1. CHD is not
//! read. A disc image is a plain dump, so nothing here needs keys. Every
//! test builds its input with [`synth`]; no game data is involved.
//!
//! The CUE, disc and storage readers are the Saturn guest's, copied: guests
//! do not depend on each other.

pub mod boot;
pub mod cue;
pub mod disc;
pub mod error;
pub mod storage;
pub mod synth;

pub use boot::Boot;
pub use cue::{CueSheet, Mode};
pub use disc::{Disc, SectorReader, Toc, Track, TrackKind};
pub use error::{Error, Result};
pub use storage::{FileStorage, Memory, Storage};
