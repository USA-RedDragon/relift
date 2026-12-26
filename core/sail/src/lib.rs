//! The shared Sail frontend of relift's template generators: a parser for
//! the Sail subset the models need, the model tables, and the staged
//! evaluator that turns the semantics of one encoding into the Rust body
//! of a lifting template. The per-CPU layer (the cut line, register
//! configuration and the decode groups) implements [`eval::Cpu`] and
//! [`stage::Form`] in the CPU's generator crate.

pub mod ast;
mod builtins;
pub mod eval;
pub mod ir;
pub mod mapping;
pub mod model;
pub mod ops;
pub mod outline;
pub mod parse;
pub mod stage;
pub mod tables;
pub mod value;
