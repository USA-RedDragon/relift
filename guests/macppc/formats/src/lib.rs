//! PowerPC Macintosh file formats, read from bytes only.
//!
//! - [`pef`]: the PEF container of every classic Mac OS PowerPC (and
//!   CFM-68K) program and library: sections, pattern-initialized data, the
//!   loader section's imports, relocations (decoded and run into fixups)
//!   and hashed exports.
//! - [`cfrg`]: the `cfrg` 0 code fragment resource, from its raw bytes.
//! - [`datafork`]: the PEF containers of a data fork, found through `cfrg`.
//! - [`oldworld`]: identification of an Old World 4 MB ROM image.
//! - [`newworld`]: the New World `Mac OS ROM` bootinfo file: its
//!   `<CHRP-BOOT>` script, constants, and `prcl` parcel chain, with
//!   [`lzss`] for its compressed parcels.
//! - [`hfsplus`]: HFS+ and HFSX volumes, bare or in an HFS wrapper: the
//!   volume header, B-trees, the catalog, forks with the extents overflow
//!   file, hard links, the attributes file listed and the journal detected.
//!
//! ROM files and system software are the user's own and are never shipped.
//! relift only identifies them here. Every test builds its input with
//! [`synth`]; no Apple or retail data is involved.

pub(crate) mod be;
pub mod cfrg;
pub mod datafork;
pub mod error;
pub mod hfsplus;
pub mod lzss;
pub mod newworld;
pub mod oldworld;
pub mod pef;
pub mod synth;

pub use error::{Error, Result};

/// What a file is, from its first bytes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// A PEF container.
    Pef,
    /// An Old World PowerPC ROM image.
    OldWorldRom,
    /// A New World `Mac OS ROM` bootinfo file.
    NewWorldRom,
}

impl Kind {
    /// What `b` is, if this crate knows it. A `cfrg` resource has no magic
    /// and is never detected; read it with [`cfrg::Cfrg::parse`].
    pub fn detect(b: &[u8]) -> Option<Kind> {
        if pef::is_pef(b) {
            Some(Kind::Pef)
        } else if newworld::detect(b) {
            Some(Kind::NewWorldRom)
        } else if oldworld::OldWorldRom::detect(b) {
            Some(Kind::OldWorldRom)
        } else {
            None
        }
    }

    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Kind::Pef => "pef",
            Kind::OldWorldRom => "oldworld-rom",
            Kind::NewWorldRom => "newworld-rom",
        }
    }
}
