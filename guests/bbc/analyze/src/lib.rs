//! What the shared 6502 discovery needs to know about a BBC Micro, as data
//! and functions a thin adapter feeds it: the entry points of the user's
//! MOS image and sideways ROMs ([`entries`]), the MOS indirection vector
//! table ([`VECTORS`]), the bank and page model of the B, B+ and Master
//! ([`map`]) and the stop report ([`stops`]). Nothing here walks code.

pub mod entries;
pub mod map;
pub mod stops;

pub use entries::{Entry, Why, entries};
pub use map::{Ctl, Layout, Model, PageMap, SlotKind, Source};
pub use stops::{Stop, StopKind, stop_report};
