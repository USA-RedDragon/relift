//! The data form of the templates' straight-line builder statements.
//!
//! Most of a template is runs of statements that each make one builder call
//! on slots of the template's value array (`v[5] = b.extract(v[3], 0, w)`).
//! As code, every such call is a call site that link-time optimization
//! inlines and compiles again, some 140,000 of them over the templates. The
//! generator (`cpus/x86/gen/src/tables.rs`) writes each run as a static
//! table of [`Op`]s instead, and the template calls [`run`] on it, which
//! makes the same builder and state calls, in the same order, with the same
//! operands, so the lifted IR is the same.

use relift_ir::{BinOp, Builder, CmpOp, Reg, Value, Width};

use super::rt::St;

/// One statement of a run; slots are indices into the template's value
/// array.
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
/// Panics where the statements would: a slot outside `v`, or an ill-typed
/// builder call.
#[inline(never)]
pub fn run(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], ops: &[Op]) {
    exec(b, st, v, |k| k, ops);
}

/// Runs `ops`, whose slot `k` is slot `at[k]` of `v`: a shared helper's
/// statements on the slots of the template that calls it.
///
/// # Panics
///
/// As [`run`], and for a slot outside `at`.
#[inline(never)]
pub fn run_at(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], at: &[u16], ops: &[Op]) {
    exec(b, st, v, |k| at[usize::from(k)], ops);
}

#[inline(always)]
fn exec(b: &mut Builder, st: &mut St<'_>, v: &mut [Value], slot: impl Fn(u16) -> u16, ops: &[Op]) {
    let v = &mut Slots(v, slot);
    for op in ops {
        match *op {
            Op::Konst(d, w, k) => v[d] = b.konst(w, k),
            Op::Extract(d, a, lo, w) => {
                v[d] = b.extract(v[a], u32::from(lo), w);
            }
            Op::Concat(d, hi, lo) => {
                v[d] = b.concat(v[hi], v[lo]);
            }
            Op::Sext(d, a, w) => v[d] = b.sext(v[a], w),
            Op::Zext(d, a, w) => v[d] = b.zext(v[a], w),
            Op::Bin(d, o, x, y) => {
                v[d] = b.bin(o, v[x], v[y]);
            }
            Op::Cmp(d, o, x, y) => {
                v[d] = b.cmp(o, v[x], v[y]);
            }
            Op::Select(d, c, x, y) => {
                v[d] = b.select(v[c], v[x], v[y]);
            }
            Op::Not(d, a) => v[d] = b.not(v[a]),
            Op::And(d, x, y) => v[d] = b.and(v[x], v[y]),
            Op::Or(d, x, y) => v[d] = b.or(v[x], v[y]),
            Op::Get(d, r) => v[d] = st.get(b, r),
            Op::Set(r, a) => st.set(b, r, v[a], None),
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
