//! Build-time code discovery for SNES and Super Famicom cartridges, with
//! no trace and no per-game input, on the shared engine of
//! `relift-discover`.
//!
//! The walk runs the lifted IR of each 65C816 instruction
//! (`relift-cpu-w65c816`) on abstract values over the board's power-on
//! address map (`relift-snes-formats`). A unit is a block address: the
//! 24-bit address with the mode field (E, M and X) above it, so the
//! instructions that change the mode (`REP`, `SEP`, `XCE`, `PLP`, `RTI`)
//! lead to the units of the new mode, and code reached in two modes is two
//! units. The direct page and data bank are part of a frame's context, so
//! a function called with constant `D` and `DB` resolves its direct-page
//! and absolute addresses.
//!
//! The walk starts at RESET in emulation mode with `D` and `DB` 0, then
//! takes the native NMI and IRQ vectors in every native mode the main code
//! runs in (the emulation ones when it never leaves emulation mode).
//! `BRK` and `COP` are calls through their vectors. It follows direct
//! branches, `JSR`/`JSL` and their returns, resolves `JMP (abs,X)` and
//! `JSR (abs,X)` through ROM tables, returns to pushed addresses (`PEA`,
//! or a table entry pushed with `PHA`, then `RTS`), and reports every
//! transfer it cannot resolve: indirect sites with unknown targets,
//! transfers into work RAM (code copied there at run time), bytes that are
//! no instruction and targets whose mode is unknown. Nothing is guessed or
//! interpreted past one.

mod analysis;
mod arch;
mod report;
mod rewrite;

pub use analysis::{Config, analyze, analyze_rom};
pub use arch::{mode_of, unit};
pub use report::{Miss, Report, Site, Stop};
