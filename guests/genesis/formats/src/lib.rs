//! The Genesis and Mega Drive cartridge format: raw and interleaved
//! images, the `$100-$1FF` header with its checksum, system detection,
//! the extra memory descriptor, the region field and a static first guess
//! at the mapper.
//!
//! Sources: the plutiedev ROM header, SRAM and cartridge banking pages and
//! the Sega Retro header page. Mappers are named here and modelled by the
//! runtime; this crate only reads bytes. A cartridge image is a plain ROM
//! dump, so nothing here needs keys or decryption. Every test builds its
//! input with [`synth`]; no game data is involved.

pub mod cartridge;
pub mod container;
pub mod error;
pub mod header;
pub mod mapper;
pub mod region;
pub mod synth;
pub mod system;

pub use cartridge::Cartridge;
pub use container::Container;
pub use error::{Error, Result};
pub use header::{ExtraMemory, Header, RamDesc, RamWidth};
pub use mapper::{MapperDecision, MapperKind};
pub use region::{RegionField, RegionStyle, VideoRegion};
pub use system::{System, SystemString};
