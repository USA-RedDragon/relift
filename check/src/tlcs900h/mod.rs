//! The TLCS-900/H checker: `relift-cpu-tlcs900h` lifts each instruction
//! with the templates generated from our Sail model, the IR interpreter runs
//! it, and `--oracle ares-tlcs900h` compares the result with the TLCS-900H
//! core of ares, a separate process (`ares.rs`, `check/oracle/ares`).

mod ares;
pub mod cli;
mod cpu;
