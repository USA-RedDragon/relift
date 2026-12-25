//! PS Vita executable formats, read from decrypted bytes only: the SCE
//! header of a SELF that wraps an already decrypted ELF, ELF32 ARM with the
//! SCE types, `sce_module_info` with the export and import tables by NID, the
//! SCE relocation forms with the ARM relocation codes, the load function that
//! maps segments at given bases, `PARAM.SFO` and the app tree.
//!
//! Sources: the MIT-licensed vita-toolchain headers for the module info and
//! library table layouts and the relocation entry bit fields, the ELF for the
//! ARM Architecture relocation codes through the `object` crate, and public
//! Vita format documentation for the SCE header. A SELF whose segments are
//! marked encrypted is refused by [`Error::Encrypted`], which asks for a
//! decrypted dump. No emulator source was read, and every test builds its
//! input with [`synth`].

mod bytes;
pub mod elf;
pub mod error;
pub mod load;
pub mod module;
pub mod reloc;
pub mod self_hdr;
pub mod sfo;
pub mod synth;
pub mod tree;

pub use elf::{Kind, Phdr, VitaElf};
pub use error::{Error, Result};
pub use load::{Image, Mapped, load};
pub use module::{Export, Import, Module, ModuleInfo, Symbol};
pub use reloc::SceReloc;
pub use self_hdr::SelfFile;
pub use sfo::{Sfo, Value};
pub use tree::{App, DirTree, Tree};
