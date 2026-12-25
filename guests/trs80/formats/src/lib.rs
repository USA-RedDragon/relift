//! TRS-80 (Model I, III and 4) file formats: DOS `/CMD` load modules,
//! `.cas` cassette images at 500 and 1500 baud (SYSTEM, BASIC, source and
//! best-effort Level I tapes), and the JV1, JV3 and DMK disk images with
//! sector lookup by track, side and sector and the controller's CRC
//! checks.
//!
//! Sources: the record and tape layouts of the trs-80.com file format
//! pages and the Radio Shack technical reference handbooks, and MAME's
//! BSD-3-Clause `trs80_quik.cpp`, `trs_cas.cpp`, `trs80_dsk.cpp` and
//! `dmk_dsk.cpp` read for facts only. The crate reads bytes and does no
//! I/O. Every test builds its input with [`synth`]; no program or disk
//! data from a release is involved.

pub mod cas;
pub mod cmd;
pub mod crc;
pub mod disk;
pub mod dmk;
pub mod error;
pub mod image;
pub mod jv1;
pub mod jv3;
pub mod synth;

pub use cas::Cas;
pub use cmd::Cmd;
pub use disk::{Dam, Sector};
pub use dmk::Dmk;
pub use error::{Error, Result};
pub use image::{File, Kind, Machine};
pub use jv1::Jv1;
pub use jv3::Jv3;
