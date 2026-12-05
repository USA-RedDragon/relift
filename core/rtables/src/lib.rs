//! The data form of the Sail lifting templates and its interpreter.
//!
//! Template generators (`cpus/*/gen`) write the statements of a lifting
//! template that make one builder or state call on value slots as static
//! tables of [`Op`]s, and the template calls [`run`] (or [`run_at`] in a
//! shared helper, whose slot `k` is the caller's slot `at[k]`) on them. The
//! interpreter makes the same calls in the same order with the same
//! operands as the code it replaces, so the lifted IR is the same. As code,
//! those calls were most of relift's machine code, which every release link
//! compiled again; the AArch64 machine outliner holds a function's code until
//! codegen ends, so they set most of the arm64 link's peak memory
//! (`.work/design/sail-tables.md`).
//!
//! This runs only while relift lifts: no emitted code and no runtime uses it
//! (the workspace charter checks it).

use relift_ir::{BinOp, Builder, CmpOp, Reg, Value, Width};

/// The guest state a template reads and writes; a CPU's template state
/// implements it for the [`Op::Get`], [`Op::Set`] and [`Op::Used`] entries.
/// A CPU whose tables hold none of those uses [`NoState`].
pub trait State {
    /// The current value of `r`.
    fn get(&mut self, b: &mut Builder, r: Reg) -> Value;
    /// Writes `v` to `r`.
    fn set(&mut self, b: &mut Builder, r: Reg, v: Value);
    /// Marks the instruction byte at offset `k` as used.
    fn used(&mut self, k: u32);
}

/// The state of a CPU whose tables make no state calls.
///
/// # Panics
///
/// Its methods panic: a table with a state entry needs the CPU's state.
pub struct NoState;

impl State for NoState {
    fn get(&mut self, _b: &mut Builder, _r: Reg) -> Value {
        unreachable!("a state entry in tables for a CPU without state entries")
    }

    fn set(&mut self, _b: &mut Builder, _r: Reg, _v: Value) {
        unreachable!("a state entry in tables for a CPU without state entries")
    }

    fn used(&mut self, _k: u32) {
        unreachable!("a state entry in tables for a CPU without state entries")
    }
}

/// One statement; slots index the template's value array.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Op {
    /// `v[d] = b.konst(w, k)`.
    Konst(u16, Width, u128),
    /// `v[d] = b.extract(v[a], lo, w)`.
    Extract(u16, u16, u16, Width),
    /// `v[d] = b.concat(v[hi], v[lo])`.
    Concat(u16, u16, u16),
    /// `v[d] = b.sext(v[a], w)`.
    Sext(u16, u16, Width),
    /// `v[d] = b.zext(v[a], w)`.
    Zext(u16, u16, Width),
    /// `v[d] = b.bin(op, v[a], v[b])`.
    Bin(u16, BinOp, u16, u16),
    /// `v[d] = b.cmp(op, v[a], v[b])`.
    Cmp(u16, CmpOp, u16, u16),
    /// `v[d] = b.select(v[c], v[a], v[b])`.
    Select(u16, u16, u16, u16),
    /// `v[d] = b.not(v[a])`.
    Not(u16, u16),
    /// `v[d] = b.and(v[a], v[b])`.
    And(u16, u16, u16),
    /// `v[d] = b.or(v[a], v[b])`.
    Or(u16, u16, u16),
    /// `v[d] = st.get(b, r)`.
    Get(u16, Reg),
    /// `st.set(b, r, v[a], None)`.
    Set(Reg, u16),
    /// `st.used(k)`.
    Used(u32),
}

/// Runs `ops` on the value array `v`.
///
/// # Panics
///
/// Where the statements would: a slot outside `v`, or an ill-typed builder
/// call.
#[inline(never)]
pub fn run<S: State>(b: &mut Builder, st: &mut S, v: &mut [Value], ops: &[Op]) {
    exec(b, st, v, |k| k, ops);
}

/// Runs `ops`, whose slot `k` is slot `at[k]` of `v`: a shared helper's
/// statements on the slots of the template that calls it.
///
/// # Panics
///
/// As [`run`], and for a slot outside `at`.
#[inline(never)]
pub fn run_at<S: State>(b: &mut Builder, st: &mut S, v: &mut [Value], at: &[u16], ops: &[Op]) {
    exec(b, st, v, |k| at[usize::from(k)], ops);
}

#[inline(always)]
fn exec<S: State>(
    b: &mut Builder,
    st: &mut S,
    v: &mut [Value],
    slot: impl Fn(u16) -> u16,
    ops: &[Op],
) {
    let v = &mut Slots(v, slot);
    for op in ops {
        match *op {
            Op::Konst(d, w, k) => v[d] = b.konst(w, k),
            Op::Extract(d, a, lo, w) => v[d] = b.extract(v[a], u32::from(lo), w),
            Op::Concat(d, hi, lo) => v[d] = b.concat(v[hi], v[lo]),
            Op::Sext(d, a, w) => v[d] = b.sext(v[a], w),
            Op::Zext(d, a, w) => v[d] = b.zext(v[a], w),
            Op::Bin(d, o, x, y) => v[d] = b.bin(o, v[x], v[y]),
            Op::Cmp(d, o, x, y) => v[d] = b.cmp(o, v[x], v[y]),
            Op::Select(d, c, x, y) => v[d] = b.select(v[c], v[x], v[y]),
            Op::Not(d, a) => v[d] = b.not(v[a]),
            Op::And(d, x, y) => v[d] = b.and(v[x], v[y]),
            Op::Or(d, x, y) => v[d] = b.or(v[x], v[y]),
            Op::Get(d, r) => v[d] = st.get(b, r),
            Op::Set(r, a) => st.set(b, r, v[a]),
            Op::Used(k) => st.used(k),
        }
    }
}

/// The value array with a slot map.
struct Slots<'v, F>(&'v mut [Value], F);

impl<F: Fn(u16) -> u16> core::ops::Index<u16> for Slots<'_, F> {
    type Output = Value;

    fn index(&self, k: u16) -> &Value {
        &self.0[usize::from((self.1)(k))]
    }
}

impl<F: Fn(u16) -> u16> core::ops::IndexMut<u16> for Slots<'_, F> {
    fn index_mut(&mut self, k: u16) -> &mut Value {
        &mut self.0[usize::from((self.1)(k))]
    }
}
