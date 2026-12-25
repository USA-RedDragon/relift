//! Readers for 3DO disc formats: the Opera file system on a disc image
//! (2048-byte sectors or raw 2352-byte Mode 1 sectors) and the AIF
//! executable header. Bytes only; no game data is embedded.

pub mod aif;
pub mod error;
pub mod image;
pub mod opera;
pub mod synth;

pub use aif::{Aif, EntryWord};
pub use error::{Error, Result};
pub use image::{Image, SectorLayout};
pub use opera::{Entry, Kind, Label, Volume};
