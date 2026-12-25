//! Apple II disk and ROM images. Sector images (`.dsk`, `.do`, `.po`,
//! `.d13`), `.nib`, WOZ 1 and 2 and 2IMG files all read into one track model:
//! a ring of bits per quarter track that the Disk II logic state sequencer
//! reads the same way for every format. Sector images are nibblized with
//! 6-and-2 (16 sectors) or 5-and-3 (13 sectors) coding, and tracks are
//! denibblized for catalogs and tests. DOS 3.3 and ProDOS directories are
//! read, never written.
//!
//! Sources: Applesauce's WOZ reference (1.0, 2.0, 2.1), the 2IMG
//! specification, and the published layouts in "Beneath Apple DOS" and
//! "Beneath Apple ProDOS". ROM files are only classified by size and reset
//! vector; no Apple ROM content is embedded. Tests build their input with
//! [`synth`].

pub mod crc;
pub mod dos33;
pub mod error;
pub mod gcr;
pub mod image;
pub mod nib;
pub mod order;
pub mod prodos;
pub mod rom;
pub mod sector;
pub mod synth;
pub mod track;
pub mod twoimg;
pub mod woz;

pub use error::{Error, Result};
pub use image::{Catalog, Container, Image};
pub use rom::{Model, RomInfo, RomKind};
pub use sector::{Order, SectorImage};
pub use track::{Disk, Media, Track};
