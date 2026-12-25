//! Build-time code discovery for Atari ST programs, with no trace and no
//! per-program input.
//!
//! The 68000 walk is the shared discovery of `relift-analyze` over the
//! 68000 frontend (`relift-cpu-m68k`): functions by reachability from the
//! entry, direct calls, code addresses the program computes and jump
//! tables. This crate adds what is ST: the inputs and where each loads, the
//! seeds (the entry, the relocated pointers that land in text), the system
//! calls the code makes (`trap #1`, `#2`, `#13`, `#14` and the line-A
//! calls), the vectors and handlers it installs (stores of code addresses
//! to the exception, MFP and system-variable slots, `Setexc`, `Xbtimer`,
//! `Mfpint`, `Supexec`), whose targets are walked as roots, and the report.
//!
//! Code that is read from raw sectors or loaded by `Pexec` is not in the
//! bytes analysed; the report names each such place as a finding that
//! needs a concrete run, which the build does once the runtime exists.
//! Every transfer the walk cannot resolve is listed with its site; the
//! walk never guesses past one.

mod input;
mod report;
mod run;
pub mod synth;
mod track;

pub use input::{Config, Error, Unit, UnitKind, units};
pub use report::{Finding, Function, Install, Open, OsCall, Report, UnitReport};
pub use run::{analyze, analyze_unit};
pub use track::slot_name;
