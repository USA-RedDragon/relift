//! The file formats of the ZX Spectrum (48K, 128K, +2, +3) and the Amstrad CPC
//! (464, 664, 6128): tapes (TAP, TZX, CDT), snapshots (`.z80`, Spectrum and
//! CPC `.sna`), disks (CPCEMU DSK and Extended DSK), ROM identification by
//! hash, and detection from content. Container framing of everything but the
//! CPC `.sna` comes from the `format198x` crates; the pulse expansion of
//! tapes, the neutral snapshot state, the directory and header reading of
//! disks and the CPC `.sna` reader are written here. Every test builds its
//! input with [`synth`]; no game or ROM data is involved.

pub mod detect;
pub mod disk;
pub mod error;
pub mod machine;
pub mod rom;
pub mod snapshot;
pub mod synth;
pub mod tape;

pub use detect::{Basis, Detection, Kind, detect};
pub use error::{Error, Result};
pub use machine::{Family, Machine};
