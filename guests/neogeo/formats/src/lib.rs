//! Neo Geo cartridge sets and Neo Geo CD discs.
//!
//! A cartridge set is the P (68000 program), S (fix layer), M1 (Z80 music),
//! V (ADPCM voice) and C (sprite, interleaved pairs) ROMs, either in a
//! TerraOnion `.neo` container or as loose files described by role. Only
//! decrypted data is accepted: a set that is declared encrypted or
//! protected (CMC graphics and fix data, an encrypted M1, PCM2 voices, SMA
//! or PVC program protection), that has no fix ROM, or whose P ROM does not
//! carry the `NEO-GEO` signature is refused with an error that says why.
//! Nothing here decrypts anything.
//!
//! A disc is a cue sheet and its data track; the data track is read as
//! ISO 9660 to find `IPL.TXT` and parse its load list.
//!
//! Sources: the neogeodev wiki (the `.neo` header, the IPL file, the CD
//! structure) and the hardware facts in ares. Every test builds its input
//! with [`synth`]; no game data is involved.

pub mod cd;
pub mod error;
pub mod neo;
pub mod porder;
pub mod set;
pub mod synth;

pub use cd::{Cue, Ipl, IplEntry, Track, TrackKind};
pub use error::{Error, Refusal, Result};
pub use neo::NeoHeader;
pub use porder::ByteOrder;
pub use set::{Declared, LooseSet, ProgramInfo, Role, Set, Source};
