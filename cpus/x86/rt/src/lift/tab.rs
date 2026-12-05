//! The data form of the templates' straight-line builder statements: the
//! shared tables of `relift-rtables`, run on this CPU's template state. The
//! generator (`cpus/x86/gen/src/tables.rs`) writes each run of builder and
//! state calls as a static table of [`Op`]s, and the template calls [`run`]
//! (or [`run_at`] in a shared helper) on it, which makes the same calls in
//! the same order with the same operands, so the lifted IR is the same.

use relift_ir::{Builder, Reg, Value};

pub use relift_rtables::Op;

use super::rt::St;

impl relift_rtables::State for St<'_> {
    fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        St::get(self, b, r)
    }

    fn set(&mut self, b: &mut Builder, r: Reg, v: Value) {
        St::set(self, b, r, v, None);
    }

    fn used(&mut self, k: u32) {
        St::used(self, k);
    }
}

/// Runs `ops` on the value array `v` (`relift_rtables::run`).
///
/// # Panics
///
/// Where the statements would: a slot outside `v`, or an ill-typed builder
/// call.
pub fn run(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], ops: &[Op]) {
    relift_rtables::run(b, st, v, ops);
}

/// Runs `ops`, whose slot `k` is slot `at[k]` of `v` (`relift_rtables::run_at`).
///
/// # Panics
///
/// As [`run`], and for a slot outside `at`.
pub fn run_at(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], at: &[u16], ops: &[Op]) {
    relift_rtables::run_at(b, st, v, at, ops);
}
