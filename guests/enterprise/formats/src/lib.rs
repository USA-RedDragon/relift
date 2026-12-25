//! Enterprise 64/128 formats: EXOS files, a series of modules each led by a
//! 16-byte header (new application programs loaded at 0x0100, absolute and
//! relocatable system extensions, user relocatable modules, BASIC programs,
//! end of file), the EXOS relocatable bit stream, and EXDOS disk images,
//! which are FAT12 volumes in the MS-DOS layout.
//!
//! Every test builds its input with [`synth`]; no game data is involved.

pub mod error;
pub mod exos;
pub mod fat;
pub mod reloc;
pub mod synth;

pub use error::{Error, Result};
pub use exos::{Module, ModuleType};
pub use fat::{DirEntry, Volume};
