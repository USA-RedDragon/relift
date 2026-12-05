//! The data form of the templates' straight-line builder statements: the
//! shared tables of `relift-rtables`. The generator
//! (`cpus/arm64/gen/src/tables.rs`) writes each run of builder calls on value
//! slots as a static table of [`Op`]s, and [`run`] makes the same calls in
//! the same order with the same operands, so the lifted IR is the same. This
//! runs only while relift lifts, never in emitted code.

use relift_ir::{Builder, Value};

pub use relift_rtables::Op;

/// Runs `ops` on the value array `v`; arm64 tables make no state calls.
///
/// # Panics
///
/// Where the statements would: a slot outside `v`, or an ill-typed builder
/// call.
pub fn run(b: &mut Builder, v: &mut [Value], ops: &[Op]) {
    relift_rtables::run(b, &mut relift_rtables::NoState, v, ops);
}
