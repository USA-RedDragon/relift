//! The PlayStation 3 executable format: a decrypted PPU ELF64 big-endian
//! program (`e_machine` 21, OS ABI `0x66` or 0) with the PS3's program
//! header types, the import and export library tables, FNIDs, and the SPU
//! ELFs embedded in its data, and the `PARAM.SFO` of a game tree.
//!
//! Only decrypted input is read: an ELF, as the SDK produces it or as a
//! decrypted `EBOOT.BIN` yields. A SELF or SPRX (`SCE\0` header) is refused
//! with a request to decrypt it first. Tests build their input from the
//! SDK sample in `guests/ps3/guest/tests/ps3` or from [`synth`].

mod bytes;
pub mod elf;
pub mod error;
pub mod fnid;
pub mod sfo;
pub mod spu;
pub mod synth;

pub use elf::{
    EmbeddedSpu, Export, ExportSym, Import, ImportSym, Ppu, ProcParam, PrxParam, Segment, Tls,
};
pub use error::{Error, Result};
pub use fnid::fnid;
pub use sfo::Sfo;
pub use spu::{SpuElf, SpuSegment};
