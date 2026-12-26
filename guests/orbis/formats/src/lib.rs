//! PlayStation 4 and PlayStation 5 file formats. Both consoles run
//! x86-64 programs as Sony ELF64 files on a FreeBSD-derived kernel and bind
//! system library calls by NID, so one reader serves both:
//!
//! - [`elf`]: decrypted executables and modules (`eboot.bin`, `.prx`,
//!   `.sprx` after decryption), their Sony segments and dynamic tables.
//! - [`fself`]: the PS4 and PS5 fake SELF (every segment in the clear),
//!   unwrapped to its ELF.
//! - [`nid`]: NIDs and the `NID#library#module` symbol name form.
//! - [`names`]: the symbol names relift knows for NIDs, with their sources.
//! - [`sfo`]: the PS4's `param.sfo`.
//! - [`param`]: the PS5's `param.json`.
//! - [`synth`]: small Sony ELF files built for tests.
//!
//! Only decrypted input is read. [`SonyElf::parse`] takes an ELF;
//! [`to_elf`] also unwraps a PS4 or PS5 fake SELF. A SELF with an
//! encrypted segment is refused with [`Error::Encrypted`]; relift has no
//! decryption and never will.

mod bytes;
pub mod elf;
pub mod error;
pub mod fself;
pub mod names;
pub mod nid;
pub mod param;
pub mod sfo;
pub mod synth;

pub use elf::{
    Binding, Container, Dynamic, Layout, LibraryRef, ModuleRef, ProcParam, Rela, Segment, SonyElf,
    Symbol, container,
};
pub use error::{Error, Result};
pub use fself::{FakeSelf, to_elf};
pub use nid::{NidName, nid};
pub use param::ParamJson;
pub use sfo::Sfo;
