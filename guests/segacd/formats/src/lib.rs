//! Sega CD disc images: CUE sheets, ISO and raw BIN, CHD, TOC and sector
//! access, ISO 9660 files and the Sega boot header. Reads bytes only.
//!
//! CUE sheets go through `rcue` and CHD through `chd`; ISO 9660 has its own
//! small reader. This crate adds the timeline (MSF, pregaps, lead-in), raw sector
//! synthesis and the Sega boot header, which none of them have.

pub mod boot;
pub mod chd_image;
pub mod cue;
pub mod disc;
pub mod error;
pub mod iso;
pub mod msf;
pub mod source;

pub use boot::{BootHeader, Region};
pub use disc::{Disc, SectorEdc, Track, TrackKind};
pub use error::Error;
pub use iso::{Entry, Iso};
pub use msf::{LEAD_IN, Msf};
pub use source::ByteSource;

/// User data bytes in a sector.
pub const USER_SIZE: usize = 2048;
/// Raw bytes in a sector.
pub const RAW_SIZE: usize = 2352;
/// The 12-byte sync pattern that opens a raw data sector.
pub const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];
