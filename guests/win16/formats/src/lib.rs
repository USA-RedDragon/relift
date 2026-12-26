//! 16-bit Windows executables in the NE ("New Executable") format, read from
//! the layout of Microsoft's "Executable-File Header Format" (Windows 3.1
//! SDK): the MZ stub, the NE header, the segment table and each segment's
//! data and relocation records, the entry table, the resident and
//! non-resident name tables, the module reference and imported name tables
//! and the resource table with its payloads (strings, menus, dialogs,
//! accelerators, icons, cursors, bitmaps, fonts, version information and
//! the name table). Applications, DLLs, drivers and font files all
//! use it. Every test builds its input with [`synth`]; no Microsoft file and
//! no program of anyone else is involved.

pub mod accel;
pub mod bitmap;
pub mod dialog;
pub mod entry;
pub mod error;
pub mod font;
pub mod header;
pub mod icon;
pub mod menu;
pub mod module;
pub mod mz;
pub mod names;
pub mod nametable;
pub(crate) mod reader;
pub mod reloc;
pub mod resource;
pub mod segment;
pub mod strings;
pub mod synth;
pub mod version;

pub use entry::{Entry, EntryFlags, EntryKind};
pub use error::{Error, Result};
pub use header::{Header, ModuleFlags, NE_HEADER_LEN, SegOff, TargetOs};
pub use module::Module;
pub use mz::{MZ_HEADER_LEN, Mz};
pub use names::Name;
pub use reloc::{OsFixup, Reloc, Source, Target};
pub use resource::{ResId, Resource, ResourceFlags, ResourceTable, ResourceType};
pub use segment::{Segment, SegmentFlags};

pub(crate) fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

pub(crate) fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}
