//! The data form of the templates' straight-line builder statements and its
//! interpreter. The generator (`cpus/arm64/gen/src/tables.rs`) writes each
//! run of builder calls on value slots as a static table of [`Op`]s, and
//! [`run`] makes the same calls in the same order with the same operands, so
//! the lifted IR is the same. This runs only while relift lifts, never in
//! emitted code.

use relift_ir::{BinOp, Builder, CmpOp, Value, Width};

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
}

/// Runs `ops` on the value array `v`.
///
/// # Panics
///
/// Where the statements would: a slot outside `v`, or an ill-typed builder
/// call.
#[inline(never)]
pub fn run(b: &mut Builder, v: &mut [Value], ops: &[Op]) {
    let at = |k: u16| usize::from(k);
    for op in ops {
        match *op {
            Op::Konst(d, w, k) => v[at(d)] = b.konst(w, k),
            Op::Extract(d, a, lo, w) => v[at(d)] = b.extract(v[at(a)], u32::from(lo), w),
            Op::Concat(d, x, y) => v[at(d)] = b.concat(v[at(x)], v[at(y)]),
            Op::Sext(d, a, w) => v[at(d)] = b.sext(v[at(a)], w),
            Op::Zext(d, a, w) => v[at(d)] = b.zext(v[at(a)], w),
            Op::Bin(d, o, x, y) => v[at(d)] = b.bin(o, v[at(x)], v[at(y)]),
            Op::Cmp(d, o, x, y) => v[at(d)] = b.cmp(o, v[at(x)], v[at(y)]),
            Op::Select(d, c, x, y) => v[at(d)] = b.select(v[at(c)], v[at(x)], v[at(y)]),
            Op::Not(d, a) => v[at(d)] = b.not(v[at(a)]),
            Op::And(d, x, y) => v[at(d)] = b.and(v[at(x)], v[at(y)]),
            Op::Or(d, x, y) => v[at(d)] = b.or(v[at(x)], v[at(y)]),
        }
    }
}
