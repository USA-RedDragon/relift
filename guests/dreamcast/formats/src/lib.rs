//! The Dreamcast disc and boot formats: GDI and cue sheets, raw 2352 and
//! cooked 2048 byte sectors, the GD-ROM address map with its 150 sector
//! pregap and the high-density area at LBA 45000, the ISO9660 reader, the
//! IP.BIN meta area, CHD images (through the `chd` crate), the boot program (with the MIL-CD scrambling
//! permutation), the SH-4 ELF loader for homebrew, and the user's boot ROM and
//! flash images (structure checks and a generated default flash).
//!
//! Sources: the public GDI and cue sheet conventions, ECMA-119 for ISO9660,
//! the public IP.BIN layout and the public MIL-CD boot file permutation. All
//! inputs are decrypted; nothing here is cryptography. Every function takes
//! bytes from its caller and returns bytes; nothing opens a file. Every
//! test builds its input with [`synth`]; no game data is involved.

pub mod boot;
pub mod bootrom;
pub mod chd;
pub mod cue;
pub mod disc;
pub mod elf;
pub mod error;
pub mod flash;
pub mod gdi;
pub mod ipbin;
pub mod iso9660;
pub mod sector;
pub mod synth;

pub use boot::{BootProgram, LOAD_ADDRESS, Scrambling};
pub use bootrom::BootRom;
pub use chd::ChdImage;
pub use cue::{Area, Cue, CueFile, CueTrack};
pub use disc::{Disc, Source, Track, TrackKind};
pub use elf::{ElfImage, Segment};
pub use error::{Error, Result};
pub use flash::{Flash, Language, Region, Settings, SysCfg};
pub use gdi::{Gdi, GdiTrack};
pub use ipbin::IpBin;
pub use iso9660::{Entry, Iso9660};
pub use sector::{RawHeader, SECTOR_COOKED, SECTOR_RAW};
