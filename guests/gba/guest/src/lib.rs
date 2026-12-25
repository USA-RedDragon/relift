//! The Game Boy Advance guest: the ARMv4T frontend over
//! `relift-cpu-arm32` for the runtime's GBA layer (`runtime/guests/gba/run`),
//! and a ROM, analyzed by `relift-gba-analyze`, lifted into one unit with the
//! program files that run it.

pub mod frontend;
pub mod program;

/// The optimization of lifted code in a dev build (`relift run`); a release
/// build uses `RELEASE_LIFTED_OPT`. Every access is a bus
/// call, so the lifted bodies are a small part of a run, and -O0 compiles
/// fastest.
pub const LIFTED_OPT: &str = "-O0";
