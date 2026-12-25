//! The V30MZ checker: `relift-cpu-x86-v30mz` lifts each instruction with
//! the templates generated from our Sail model, the IR interpreter runs
//! it, and `--oracle ares-v30mz` compares the result with the V30MZ core of
//! ares, a separate process (`ares.rs`, `check/oracle/ares`).

mod ares;
pub mod cli;
mod cpu;
