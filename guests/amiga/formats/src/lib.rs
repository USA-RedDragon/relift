//! The Amiga and CD32 import formats: floppy images (ADF and the
//! extended ADF with raw MFM tracks), the Amiga MFM track layout, the Old
//! and Fast File Systems, the bootblock, AmigaDOS hunk executables, hard
//! disk images with the Rigid Disk Block, and Kickstart ROM
//! identification.
//!
//! Sources: the ADF FAQ (Laurent Clevy), the AmigaDOS Technical Reference
//! (hunk and filesystem chapters), the Amiga ROM Kernel Reference Manual
//! (Devices: trackdisk MFM layout; Libraries: the Rigid Disk Block) and the
//! UAE extended ADF description. This crate only reads and builds bytes:
//! the machine is the runtime's job. A Kickstart ROM is identified, never
//! shipped, and an encrypted ROM file is refused, never decrypted. Every
//! test builds its input with [`synth`]; no game or ROM data is involved.

pub mod adf;
pub mod be;
pub mod bootblock;
pub mod error;
pub mod extadf;
pub mod fs;
pub mod hunk;
pub mod image;
pub mod kickstart;
pub mod mfm;
pub mod rdb;
pub mod synth;

pub use adf::{Adf, Density};
pub use bootblock::{Bootblock, DosType};
pub use error::{Error, Result};
pub use extadf::{ExtAdf, Track, TrackKind};
pub use fs::{Entry, EntryKind, Volume};
pub use hunk::{Hunk, HunkFile, HunkKind, MemKind};
pub use image::{Image, Kind};
pub use kickstart::Kickstart;
pub use rdb::{HardDisk, Partition};
