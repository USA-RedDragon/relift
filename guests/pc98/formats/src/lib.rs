//! PC-98 disk and file formats on top of `relift-diskimg`: the boot sector and
//! IPL check, the hard disk partition table, read-only FAT12 and FAT16
//! volumes (BPB at 0x0B, logical sectors of 256 to 2048 bytes, the old NEC 2HD
//! floppies without a BPB by known geometry), MZ EXE and COM headers, and
//! validation of user supplied `FONT.ROM` and `font.bmp` files.
//!
//! The partition table, FAT and layout facts follow the neetan project
//! (BSD-3-Clause, see `NOTICE-neetan`): `crates/device/src/disk/format.rs`
//! for the BPB, partition entry and NEC layout facts and
//! `crates/software_renderer/src/pc98_font.rs` for the V98 font layout. The
//! code is written for relift. Every test builds its input with [`synth`]; no
//! disk, ROM, font or game data is involved.

pub mod boot;
pub mod disk;
pub mod error;
pub mod exe;
pub mod fat;
pub mod font;
pub mod partition;
pub mod source;
pub mod synth;

pub use boot::{BootSector, Bpb};
pub use disk::Disk;
pub use error::{Error, Result};
pub use exe::{COM_ENTRY, Com, MzHeader, Program};
pub use fat::{DirEntry, Fat, FatKind, known_bpb};
pub use font::{FontInfo, FontLayout, FontRegion};
pub use partition::{Partition, PartitionTable};
pub use source::{BytesSource, ImageSource, Source};
