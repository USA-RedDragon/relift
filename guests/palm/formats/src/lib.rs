//! Palm OS database files, read from the layout of the Palm File Format
//! Specification: the 78-byte header of a record database (`.pdb`, `.pqa`)
//! or resource database (`.prc`), its record or resource list, the app info
//! and sort info blocks, the standard category block, Palm dates, the web
//! clipping launch header and the resources of a 68k application
//! (`code 0`, `data 0`, `pref`, `tver`, `tAIN`), bitmap families (`Tbmp`,
//! `tAIB`, web clipping icons) and fonts (`NFNT`, `nfnt`). Every test builds its input
//! with [`synth`]; no Palm ROM, app or game data is involved.

pub mod app;
pub mod bitmap;
pub mod category;
pub mod code;
pub mod data0;
pub mod date;
pub mod db;
pub mod error;
pub mod font;
pub mod header;
pub mod pqa;
pub mod synth;

pub use app::App;
pub use bitmap::{Bitmap, BitmapFlags, Compression, Family, Pixels};
pub use category::CategoryInfo;
pub use code::{Code0, JumpEntry, JumpTable, Pref};
pub use data0::{Data0, InitBlock};
pub use date::{Epoch, PalmDate};
pub use db::{Database, Entries, Kind, Layout, Record, RecordAttributes, Region, Resource, Span};
pub use error::{Error, Result};
pub use font::{Font, Glyph};
pub use header::{Attributes, FourCc, HEADER_LEN, Header};
pub use pqa::PqaHeader;
