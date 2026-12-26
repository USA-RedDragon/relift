//! Classic Macintosh (68k) formats: disk image and file containers, the
//! Apple Partition Map, MFS and HFS volumes, resource forks, `CODE`
//! segments, boot blocks, `vers`, `SIZE` and ROM identification. Only bytes
//! are read; nothing is written to the host. ROMs are supplied by the user
//! and never shipped. Every test builds its input with [`synth`].
//!
//! The containers and volumes sit on `fs-mac`, `dsk-apple` and
//! `part-tables` (all MIT); the resource map, `CODE`, boot block, `vers`,
//! `SIZE` and ROM readers are this crate's own.

pub mod apm;
pub mod code;
pub mod container;
pub mod error;
pub mod meta;
pub mod rom;
pub mod rsrc;
pub mod synth;
mod util;
pub mod volume;

pub use container::{Content, Image, Kind, MacFile};
pub use error::{Error, Result};
pub use rsrc::Fork;
pub use volume::{FsKind, Item, Volume};

/// A four-character code as text, bytes above 127 as Mac Roman.
pub fn code_str(t: [u8; 4]) -> String {
    util::code_str(t)
}
