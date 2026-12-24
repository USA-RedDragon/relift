//! PlayStation Portable file formats, read from decrypted bytes only: the
//! `EBOOT.PBP` container, `PARAM.SFO`, ELF executables and relocatable
//! PRX modules (module info, export and import tables keyed by NID, both
//! relocation encodings), and UMD file trees as an ISO 9660 image or an
//! extracted directory.
//!
//! Sources: the public pspsdk headers (BSD) for the module info, library
//! entry and stub layouts, the PSP developer wiki and "yet another PSP
//! documentation" for the PBP and SFO containers and the PRX program
//! headers, and prxtool (Academic Free License 2.0) for the compressed
//! relocation program. Encrypted files (`~PSP`) and the `~SCE` wrapper are
//! named by [`Error::Encrypted`] and [`Error::SceWrapper`]; nothing here
//! decrypts, and no emulator source was read.

pub mod elf;
pub mod error;
pub mod iso;
pub mod module;
pub mod pbp;
pub mod reloc;
pub mod sfo;
pub mod tree;

mod bytes;

pub use elf::{Elf, Kind, Phdr, Shdr};
pub use error::{Error, Result};
pub use iso::Iso;
pub use module::{Export, ExportEntry, Import, ImportStub, ModuleInfo};
pub use pbp::Pbp;
pub use reloc::{Reloc, RelocKind, Relocated};
pub use sfo::{Sfo, Value};
pub use tree::{DirTree, Tree};
