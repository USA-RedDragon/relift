//! The Xbox 360 executable format: an XEX2 container around a big-endian
//! PowerPC PE basefile.
//!
//! Only decrypted input is read: the file's base-file format must say
//! encryption none and compression none or basic. Encrypted, LZX and delta
//! files are refused with an error that says to decrypt and decompress them
//! first with an outside tool. This crate contains no cryptography and no
//! key material. Every test builds its input with [`synth`]; no game data is
//! involved.
//!
//! [`Xex::parse`] reads the headers and produces the basefile; [`Xex::load`]
//! parses the PE and returns the loaded [`Image`] with sections, `.pdata`
//! function table and import records.

mod bytes;
pub mod error;
pub mod pe;
pub mod synth;
pub mod xex;

pub use error::{Error, Result};
pub use pe::{Pe, PeSection, RuntimeFunction};
pub use xex::{
    BlockPair, Compression, ExecutionInfo, FileFormat, Image, ImageSection, Import, ImportKind,
    ImportLibrary, PageDescriptor, RawHeader, Resource, SectionKind, SecurityInfo, Tls, Version,
    Xex,
};
