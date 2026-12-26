//! Build-time code discovery for a Dreamcast boot ROM the user supplies,
//! with no trace and no per-ROM input.
//!
//! The SH-4 walk starts at the reset vector `0xA0000000` and runs the lifted
//! IR of each instruction (`relift-cpu-sh`, SH-4 variant) on abstract values
//! ([`relift_discover`]): delayed branches with their slots, PC-relative
//! constant pools, jump tables and code pointers. Every frame that writes the
//! first 64 KiB of system RAM is then run concretely on the same lifted
//! blocks ([`relift_discover::upload`]), so the code the ROM copies there is
//! recovered without a pattern, and the walk goes on over it from the copied
//! entry points and the system call vectors at `0x8C0000B0`. The report lists
//! every device register touched and every transfer the walk cannot
//! resolve, and traces what the ROM does with the GD-ROM's reply to SPI
//! packet 0x71. Nothing here ships, embeds, fetches or identifies a ROM.

mod analysis;
mod arch;
pub mod hw;
mod reply;
mod report;
mod run;
pub mod synth;

pub use analysis::{Config, RESET, VECTORS, analyze};
pub use arch::{phys, ram_phys};
pub use report::{Access, CopyRun, Report, Run, Trace, Use};
