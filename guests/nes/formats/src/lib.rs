//! The NES, Famicom and Famicom Disk System image formats: the iNES and NES
//! 2.0 header with its mapper, sizes, mirroring, console and timing, the
//! UNIF chunk container, FDS disk images (with and without the fwNES header)
//! and QD images, and the table that names the board of each iNES mapper
//! number. Images are plain dumps, so nothing here needs keys or decryption.
//! Every test builds its input with [`synth`]; no game data is involved.

pub mod error;
pub mod fds;
pub mod image;
pub mod ines;
pub mod mapper;
pub mod slice;
pub mod synth;
pub mod unif;

pub use error::{Error, Result};
pub use fds::{Container, DiskInfo, Fds, File, FileKind, Problem, Side};
pub use image::{Image, Kind};
pub use ines::{Console, Ines, Mirroring, Timing, Variant};
pub use mapper::{MapperInfo, Resolved, Support};
pub use slice::Slice;
pub use unif::{Chunk, Unif};
