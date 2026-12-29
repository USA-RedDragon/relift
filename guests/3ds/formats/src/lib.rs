//! The Nintendo 3DS file formats: 3DSX homebrew executables with their
//! relocating loader, decrypted NCCH/CXI containers with the extended
//! header, ExeFS (with its reverse-LZ `.code`) and RomFS (IVFC level 3
//! tree), SMDH titles and icons, CRO/CRS module headers, and BCFNT fonts
//! with [`sysfont`], the system font relift draws for itself, and
//! [`shared_font`], which reads a shared font the user dumped from their
//! own console.
//!
//! Sources: 3dbrew's format pages. Only decrypted inputs are read; an NCCH
//! that is not marked NoCrypto is refused with an error that asks for a
//! decrypted dump. Every test builds its input with [`synth`]; no retail
//! data is involved.

pub mod banner;
pub mod bcfnt;
mod bytes;
pub mod cro;
pub mod dsp;
pub mod error;
pub mod exefs;
pub mod exheader;
pub mod ids;
pub mod lz;
pub mod ncch;
pub mod romfs;
pub mod shared_font;
pub mod smdh;
pub mod synth;
pub mod sysfont;
pub mod x3dsx;

pub use cro::Cro;
pub use error::{Error, Result};
pub use exefs::ExeFs;
pub use exheader::ExHeader;
pub use ids::{Language, Regions, TitleId, TitleKind};
pub use ncch::Ncch;
pub use romfs::RomFs;
pub use smdh::Smdh;
pub use x3dsx::X3dsx;
