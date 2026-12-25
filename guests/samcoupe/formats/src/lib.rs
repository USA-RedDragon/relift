//! SAM Coupé disk formats: the 819,200-byte MGT image (tracks interleaved by
//! side) and its IMG variant (side 0 first), SAD images with their 22-byte
//! header, the SAMDOS and MasterDOS directory of 256-byte entries, the
//! 9-byte file header, a file's data through its sector chain, the boot
//! sector signature at track 4 sector 1, and SBT bootable code files.
//!
//! EDSK images of SAM disks come through the shared CPCEMU DSK reader once it
//! is on main. Every test builds its input with [`synth`]; no game data is
//! involved.

pub mod dir;
pub mod error;
pub mod image;
pub mod sbt;
pub mod synth;

pub use dir::{DiskInfo, Dos, Entry, FileType};
pub use error::{Error, Result};
pub use image::{Geometry, Image, Layout};
