//! The Wii U executable format: RPX (the title's main executable) and RPL
//! (a shared library), both ELF32 big-endian files for PowerPC with
//! Cafe OS's additions: OS/ABI `0xCA`, ABI version `0xFE`, file type
//! `0xFE01`, most sections deflated, export and import sections that name
//! functions and data by module, a CRC table, and a file-info section.
//!
//! Only decrypted input is read: a plain `.rpx` or `.rpl` file, as an
//! extracted title provides it. Every test builds its input from the
//! homebrew fixture in `tests/fixture` (devkitPPC and wut, both free) or
//! from [`synth`]; no game data is involved.
//!
//! [`Rpx::parse`] reads and inflates the sections; [`Rpx::load`] applies
//! the relocations against a caller's import resolver and returns the
//! loaded [`Image`].

// Table entries are read in fixed-size groups; the chunk size is the format's.
#![allow(clippy::chunks_exact_to_as_chunks, clippy::type_complexity)]

mod bytes;
pub mod error;
pub mod reloc;
pub mod rpx;
pub mod synth;

pub use error::{Error, Result};
pub use rpx::{Export, FileInfo, Image, Import, Rpx, Section, Symbol};
