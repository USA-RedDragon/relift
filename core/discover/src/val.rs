//! Abstract values: constants, small sets of constants and the symbols the
//! discovery reasons with (entry registers, the entry stack pointer, the
//! return address, table loads, indexed bases, RAM cells), each with an
//! offset where an addition keeps it.

use std::rc::Rc;

use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, CmpOp, ExtKind, UnOp, Width};

/// The most constants a set holds before it is unknown.
pub const SET_MAX: usize = 32;

const PAIRS_MAX: usize = 1024;

const MASK_BITS: u32 = 6;

/// A value loaded from a ROM table indexed by an unknown: entries of `size`
/// bytes from `base`, read signed or not, plus `add`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Tab {
    pub base: u32,
    pub size: u8,
    pub signed: bool,
    pub add: u32,
}

/// An abstract value of up to 32 bits.
#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Val {
    /// A constant.
    K(u32),
    /// One of a few constants.
    S(Rc<[u32]>),
    /// Anything.
    Top,
    /// The frame's entry value of a slot plus an offset.
    In(u8, u32),
    /// The frame's entry stack pointer plus an offset.
    Sp(u32),
    /// The frame's return address plus an offset.
    Ret(u32),
    /// A stack argument: what the caller left at entry stack plus `off`.
    Arg(u32, u8),
    /// What a RAM cell holds: every value stored to it.
    Ram(u32, u8),
    /// A field at an offset of an unknown object.
    Fld(u32, u8),
    /// What a RAM cell of a pointer holds, plus an offset.
    RamOff(u32, u32),
    /// The bytes at offset `off` of what a RAM cell of a pointer points
    /// at: cell, offset, size.
    Deref(u32, u32, u8),
    /// An entry of a RAM table at a constant base.
    RTab(u32, u8),
    /// An entry of a ROM table.
    Tab(Tab),
    /// A field of a ROM record table: base, size, stride.
    STab(u32, u8, u32),
    /// A constant base plus an unknown index times a stride.
    Idx(u32, u32),
    /// An unknown pointer plus an offset.
    Unk(u32),
    /// An unknown times a stride.
    Mul(u32),
    /// A load through an entry pointer slot: slot, offset, size.
    Ld(u8, u32, u8),
    /// A pointer the caller passed on the stack at entry stack plus the
    /// first offset, plus the second.
    ArgOff(u32, u32),
    /// A load through such a pointer: stack offset, offset, size.
    ALd(u32, u32, u8),
    /// The frame's stack at an offset plus an unknown index: an array of
    /// locals.
    SpIdx(u32),
    /// A pointer the caller passed on the stack at entry stack plus the
    /// offset, plus an unknown index: an array the caller owns.
    AIdx(u32),
    /// What a function's stack array at an offset holds, over the whole
    /// walk and every context: entry, offset, size.
    Stk(u32, u32, u8),
    /// A field of one of a strided run of RAM records: the address of
    /// the field in record 0, the stride and the size.
    RStr(u32, u32, u8),
    /// Bits `lo..lo + bits` of a symbol.
    Part(Rc<Val>, u8, u8),
    /// A symbol above another: high, low and the low part's bits.
    Cat(Rc<Val>, Rc<Val>, u8),
}

/// The bits of width `w`.
pub fn mask(bits: u32) -> u32 {
    if bits >= 32 {
        u32::MAX
    } else {
        (1u32 << bits) - 1
    }
}

impl Val {
    /// The value of a list of constants.
    pub fn of(mut v: Vec<u32>) -> Val {
        v.sort_unstable();
        v.dedup();
        match v.len() {
            0 => Val::Top,
            1 => Val::K(v[0]),
            n if n > SET_MAX => Val::Top,
            _ => Val::S(v.into()),
        }
    }

    /// The constants it may be, when it is constants.
    pub fn elems(&self) -> Option<Vec<u32>> {
        match self {
            Val::K(k) => Some(vec![*k]),
            Val::S(s) => Some(s.to_vec()),
            _ => None,
        }
    }

    /// The constant it is.
    pub fn k(&self) -> Option<u32> {
        match self {
            Val::K(k) => Some(*k),
            _ => None,
        }
    }

    /// Whether it is a constant or a set of them.
    pub fn konst(&self) -> bool {
        matches!(self, Val::K(_) | Val::S(_))
    }

    /// The least value that is both.
    pub fn join(&self, o: &Val) -> Val {
        if self == o {
            return self.clone();
        }
        if let Some(v) = stride_join(self, o) {
            return v;
        }
        match (self.elems(), o.elems()) {
            (Some(mut a), Some(b)) => {
                a.extend(b);
                Val::of(a)
            }
            _ => Val::Top,
        }
    }

    fn add_off(&self, k: u32, aw: u32) -> Val {
        let m = mask(aw);
        match self {
            Val::In(r, o) => Val::In(*r, o.wrapping_add(k) & m),
            Val::Sp(o) => Val::Sp(o.wrapping_add(k) & m),
            Val::Ret(o) => Val::Ret(o.wrapping_add(k) & m),
            Val::Unk(o) => Val::Unk(o.wrapping_add(k) & m),
            Val::Idx(b, s) => Val::Idx(b.wrapping_add(k) & m, *s),
            Val::Tab(t) => Val::Tab(Tab {
                add: t.add.wrapping_add(k) & m,
                ..*t
            }),
            Val::Mul(s) => Val::Idx(k & m, *s),
            Val::RamOff(c, o) => Val::RamOff(*c, o.wrapping_add(k) & m),
            Val::ArgOff(a, o) => Val::ArgOff(*a, o.wrapping_add(k) & m),
            Val::SpIdx(o) => Val::SpIdx(*o),
            Val::AIdx(o) => Val::AIdx(*o),
            _ => Val::Top,
        }
    }

    fn opaque(&self) -> bool {
        matches!(
            self,
            Val::Top
                | Val::Cat(..)
                | Val::Part(..)
                | Val::Ram(..)
                | Val::Fld(..)
                | Val::RTab(..)
                | Val::STab(..)
                | Val::Ld(..)
                | Val::Arg(..)
                | Val::Deref(..)
                | Val::ALd(..)
                | Val::Stk(..)
        )
    }
}

/// Whether `v` is a 68000 work RAM address.
fn ramish(v: u32) -> bool {
    (v & 0xFF_FFFF) >= 0xE0_0000
}

fn gcd(a: u32, b: u32) -> u32 {
    if b == 0 { a } else { gcd(b, a % b) }
}

/// The join of two values that are RAM record pointers a stride apart: a
/// strided index from the lowest.
fn stride_join(a: &Val, b: &Val) -> Option<Val> {
    let parts = |v: &Val| -> Option<(Vec<u32>, u32)> {
        match v {
            Val::Idx(b, s) if ramish(*b) && *s > 1 => Some((vec![*b], *s)),
            _ => v.elems().map(|e| (e, 0)),
        }
    };
    let (mut xs, s1) = parts(a)?;
    let (ys, s2) = parts(b)?;
    if s1 == 0 && s2 == 0 {
        return None;
    }
    xs.extend(ys);
    if !xs.iter().all(|x| ramish(*x)) {
        return None;
    }
    let lo = *xs.iter().min()?;
    let mut st = gcd(s1, s2);
    for x in &xs {
        st = gcd(st, x - lo);
    }
    (st > 1).then_some(Val::Idx(lo, st))
}

/// The widening of two different values: a strided index when both are
/// RAM record pointers a stride apart, else unknown.
pub fn widen(a: &Val, b: &Val) -> Val {
    if let (Some(x), Some(y)) = (a.elems(), b.elems()) {
        let mut v = x;
        v.extend(y);
        v.sort_unstable();
        v.dedup();
        if v.len() >= 2 && v.iter().all(|x| ramish(*x)) {
            let lo = v[0];
            let st = v.iter().fold(0, |g, x| gcd(g, x - lo));
            if st > 1 {
                return Val::Idx(lo, st);
            }
        }
        return Val::Top;
    }
    match stride_join(a, b) {
        Some(v) if v == *a => v,
        _ => Val::Top,
    }
}

fn m_aw(aw: u32) -> u32 {
    mask(aw)
}

/// Bits `lo..lo + bits` of `x`, with the parts that recombine joined.
pub fn part(x: &Val, lo: u8, bits: u8, aw: u32) -> Val {
    match x {
        Val::K(_) | Val::S(_) => extract(x, lo, u32::from(bits), aw),
        Val::Top => Val::Top,
        _ if lo == 0 && u32::from(bits) >= aw => x.clone(),
        Val::Part(y, l, _) => part(y, l + lo, bits, aw),
        _ => Val::Part(Rc::new(x.clone()), lo, bits),
    }
}

fn lift(args: &[&Val], f: &dyn Fn(&[u32]) -> u32) -> Option<Val> {
    match args {
        [Val::K(a)] => return Some(Val::K(f(&[*a]))),
        [Val::K(a), Val::K(b)] => return Some(Val::K(f(&[*a, *b]))),
        _ => {}
    }
    let mut sets = Vec::with_capacity(args.len());
    let mut n = 1usize;
    for a in args {
        let e = a.elems()?;
        n = n.saturating_mul(e.len());
        if n > PAIRS_MAX {
            return Some(Val::Top);
        }
        sets.push(e);
    }
    let mut out = Vec::with_capacity(n);
    let mut idx = vec![0usize; sets.len()];
    let mut cur = vec![0u32; sets.len()];
    loop {
        for (i, s) in sets.iter().enumerate() {
            cur[i] = s[idx[i]];
        }
        out.push(f(&cur));
        let mut i = 0;
        loop {
            if i == sets.len() {
                return Some(Val::of(out));
            }
            idx[i] += 1;
            if idx[i] < sets[i].len() {
                break;
            }
            idx[i] = 0;
            i += 1;
        }
    }
}

fn width(bits: u32) -> Width {
    Width::new(bits.max(1))
}

/// A one-operand operation of width `w`.
pub fn un(op: UnOp, a: &Val, w: u32) -> Val {
    lift(&[a], &|v| {
        eval_un(op, u128::from(v[0]), width(w)) as u32 & mask(w)
    })
    .unwrap_or(Val::Top)
}

fn submasks(m: u32) -> Val {
    let mut out = vec![0u32];
    let mut s = m;
    while s != 0 {
        out.push(s);
        s = (s - 1) & m;
    }
    Val::of(out)
}

/// A two-operand operation of width `w` on the same operand twice.
pub fn bin_same(op: BinOp, a: &Val, w: u32, aw: u32) -> Val {
    if let Some(v) = lift(&[a], &|v| {
        eval_bin(op, u128::from(v[0]), u128::from(v[0]), width(w)) as u32 & mask(w)
    }) {
        return v;
    }
    match op {
        BinOp::Xor | BinOp::Sub => Val::K(0),
        BinOp::And | BinOp::Or => a.clone(),
        BinOp::Add if w == aw => match a {
            Val::Mul(s) => Val::Mul(s.wrapping_mul(2)),
            x if x.opaque() => Val::Mul(2),
            _ => Val::Top,
        },
        _ => Val::Top,
    }
}

/// A two-operand operation of width `w`; `index` says the second operand
/// is an index (a sign or zero extension), `aw` is the address width.
pub fn bin(op: BinOp, a: &Val, b: &Val, w: u32, index: [bool; 2], aw: u32) -> Val {
    let zero = Val::K(0);
    if op == BinOp::And && (*a == zero || *b == zero) {
        return zero;
    }
    if let Some(v) = lift(&[a, b], &|v| {
        eval_bin(op, u128::from(v[0]), u128::from(v[1]), width(w)) as u32 & mask(w)
    }) {
        return v;
    }
    if op == BinOp::And {
        match (a, b) {
            (x, Val::K(m)) | (Val::K(m), x) if !x.konst() => {
                if w == aw && (*m == mask(aw) || (aw == 32 && *m == 0xFF_FFFF)) {
                    return x.clone();
                }
                if (m & mask(w)).count_ones() <= MASK_BITS {
                    return submasks(m & mask(w));
                }
            }
            _ => {}
        }
        return Val::Top;
    }
    if w != aw {
        return Val::Top;
    }
    match op {
        BinOp::Add => match (a, b) {
            (Val::Sp(x), y) | (y, Val::Sp(x))
                if y.opaque() || matches!(y, Val::Mul(_) | Val::S(_)) =>
            {
                Val::SpIdx(*x)
            }
            (Val::Arg(o, n), y) | (y, Val::Arg(o, n))
                if u32::from(*n) * 8 == aw
                    && (y.opaque() || matches!(y, Val::Mul(_) | Val::S(_)))
                    && !matches!(y, Val::Arg(..)) =>
            {
                Val::AIdx(*o)
            }
            (Val::K(k), Val::Arg(o, n)) | (Val::Arg(o, n), Val::K(k))
                if u32::from(*n) * 8 == aw =>
            {
                Val::ArgOff(*o, *k & m_aw(aw))
            }
            (Val::K(k), Val::Ram(c, s)) | (Val::Ram(c, s), Val::K(k))
                if u32::from(*s) * 8 == aw && !(index[0] || index[1]) && *k < 0x1_0000 =>
            {
                Val::RamOff(*c, *k)
            }
            (Val::K(k), x) | (x, Val::K(k)) => {
                if x.opaque() {
                    let idx = index[0] || index[1];
                    let far = if aw == 16 { 0x100 } else { 0x1_0000 };
                    if idx || *k >= far {
                        Val::Idx(*k, 1)
                    } else {
                        Val::Unk(*k)
                    }
                } else {
                    x.add_off(*k, aw)
                }
            }
            (Val::S(_), x) | (x, Val::S(_)) if matches!(x, Val::Top) => Val::Top,
            _ => Val::Top,
        },
        BinOp::Sub => match (a, b) {
            (x, Val::K(k)) => {
                if matches!(x, Val::Top) {
                    Val::Top
                } else {
                    x.add_off(k.wrapping_neg(), aw)
                }
            }
            (Val::Sp(x), Val::Sp(y)) => Val::K(x.wrapping_sub(*y) & mask(aw)),
            (Val::In(r, x), Val::In(s, y)) if r == s => Val::K(x.wrapping_sub(*y) & mask(aw)),
            _ => Val::Top,
        },
        BinOp::Mul => match (a, b) {
            (x, Val::K(s)) | (Val::K(s), x) if x.opaque() => Val::Mul(*s),
            (Val::Mul(t), Val::K(s)) | (Val::K(s), Val::Mul(t)) => Val::Mul(t.wrapping_mul(*s)),
            _ => Val::Top,
        },
        BinOp::Shl => match (a, b) {
            (x, Val::K(n)) if *n < 16 && x.opaque() => Val::Mul(1 << n),
            (Val::Mul(t), Val::K(n)) if *n < 16 => Val::Mul(t << n),
            _ => Val::Top,
        },
        _ => Val::Top,
    }
}

/// A comparison of operands of width `w`.
pub fn cmp(op: CmpOp, a: &Val, b: &Val, w: u32) -> Val {
    if let Some(v) = lift(&[a, b], &|v| {
        u32::from(eval_cmp(op, u128::from(v[0]), u128::from(v[1]), width(w)))
    }) {
        return v;
    }
    let same = a == b && !matches!(a, Val::Top);
    match (op, a, b) {
        (CmpOp::Eq, ..) if same => Val::K(1),
        (CmpOp::Ne, ..) if same => Val::K(0),
        (_, Val::Sp(x), Val::Sp(y)) => Val::K(u32::from(eval_cmp(
            op,
            u128::from(*x),
            u128::from(*y),
            width(w),
        ))),
        _ => Val::Top,
    }
}

/// `if c { a } else { b }`.
pub fn select(c: &Val, a: &Val, b: &Val) -> Val {
    match c {
        Val::K(1) => a.clone(),
        Val::K(_) => b.clone(),
        _ => a.join(b),
    }
}

/// Extension of a `from`-bit value to `to` bits.
pub fn ext(kind: ExtKind, a: &Val, from: u32, to: u32, aw: u32) -> Val {
    if let Some(v) = lift(&[a], &|v| {
        let x = v[0] & mask(from);
        let r = match kind {
            ExtKind::Sign if from < 32 && x >> (from - 1) & 1 == 1 => x | !mask(from),
            _ => x,
        };
        r & mask(to)
    }) {
        return v;
    }
    match a {
        Val::Tab(t) if u32::from(t.size) * 8 == from && t.add == 0 => Val::Tab(Tab {
            signed: kind == ExtKind::Sign,
            ..*t
        }),
        Val::Mul(s) => Val::Mul(*s),
        x if from >= aw => x.clone(),
        _ => Val::Top,
    }
}

/// Bits `lo..lo + w` of `a`; `aligned` says whether an entry slot holds an
/// even pointer.
pub fn extract_with(a: &Val, lo: u8, w: u32, aw: u32, aligned: &dyn Fn(u8) -> bool) -> Val {
    if lo == 0 && w == 1 {
        let bit = match a {
            Val::In(r, o) if aligned(*r) => Some(o & 1),
            Val::Sp(o) | Val::Ret(o) | Val::Unk(o) => Some(o & 1),
            Val::Idx(b, s) if s & 1 == 0 => Some(b & 1),
            _ => None,
        };
        if let Some(b) = bit {
            return Val::K(b);
        }
    }
    extract(a, lo, w, aw)
}

/// Bits `lo..lo + w` of `a`.
pub fn extract(a: &Val, lo: u8, w: u32, aw: u32) -> Val {
    if a.konst() && u32::from(lo) + w > 32 {
        return Val::Top;
    }
    if let Some(v) = lift(&[a], &|v| (v[0] >> lo) & mask(w)) {
        return v;
    }
    match a {
        Val::Top => Val::Top,
        Val::Mul(s) if lo == 0 => Val::Mul(*s),
        Val::Tab(t) if lo == 0 && w >= u32::from(t.size) * 8 && t.add == 0 && !t.signed => {
            Val::Tab(*t)
        }
        Val::Cat(h, l, lb) => {
            let lb = u32::from(*lb);
            if u32::from(lo) + w <= lb {
                extract(l, lo, w, aw)
            } else if u32::from(lo) >= lb {
                extract(h, lo - lb as u8, w, aw)
            } else {
                Val::Top
            }
        }
        x if lo == 0 && w >= aw => x.clone(),
        Val::Part(y, l, b) if u32::from(lo) + w <= u32::from(*b) => part(y, l + lo, w as u8, aw),
        x if w <= 32 => part(x, lo, w as u8, aw),
        _ => Val::Top,
    }
}

/// `hi` above `lo`, whose width is `lb` bits, in `w` bits.
pub fn concat(hi: &Val, lo: &Val, lb: u32, w: u32, aw: u32) -> Val {
    if (w > 32 || lb >= 32) && hi.konst() && lo.konst() {
        return Val::Cat(Rc::new(hi.clone()), Rc::new(lo.clone()), lb as u8);
    }
    if let Some(v) = lift(&[hi, lo], &|v| ((v[0] << lb) | (v[1] & mask(lb))) & mask(w)) {
        return v;
    }
    if let (Val::Part(x, a, b1), Val::Part(y, c, b0)) = (hi, lo)
        && x == y
        && u32::from(*a) == u32::from(*c) + u32::from(*b0)
        && u32::from(*b0) == lb
    {
        return part(x, *c, b0 + b1, aw);
    }
    if let Val::Part(y, 0, b0) = lo
        && u32::from(*b0) == lb
        && let Val::K(0) = hi
        && let Val::Tab(t) = &**y
        && u32::from(t.size) * 8 == lb
    {
        return (**y).clone();
    }
    if matches!(lo, Val::Tab(t) if u32::from(t.size) * 8 == lb) && *hi == Val::K(0) {
        return lo.clone();
    }
    if lb == 8
        && let (Val::Tab(h), Val::Tab(l)) = (hi, lo)
        && h.size == 1
        && l.size == 1
        && h.add == 0
        && l.add == 0
        && h.base == l.base.wrapping_add(1)
    {
        return Val::Tab(Tab {
            base: l.base,
            size: 2,
            signed: false,
            add: 0,
        });
    }
    if matches!(hi, Val::Top) && matches!(lo, Val::Top) {
        return Val::Top;
    }
    Val::Cat(Rc::new(hi.clone()), Rc::new(lo.clone()), lb as u8)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wide_slices_do_not_alias_low_bits() {
        let lo = Val::of(vec![1, 3]);
        assert_eq!(extract(&Val::K(1), 32, 1, 32), Val::Top);
        assert_eq!(extract(&lo, 31, 2, 32), Val::Top);
        let hi = Val::K(2);
        let pair = concat(&hi, &lo, 32, 64, 32);
        assert_eq!(extract(&pair, 32, 32, 32), hi);
        assert_eq!(extract(&pair, 0, 32, 32), lo);
        assert_eq!(extract(&pair, 31, 2, 32), Val::Top);
    }

    #[test]
    fn constants_sets_and_symbols() {
        let a = Val::of(vec![1, 2]);
        let b = Val::of(vec![10, 20]);
        assert_eq!(
            bin(BinOp::Add, &a, &b, 8, [false; 2], 32),
            Val::of(vec![11, 12, 21, 22])
        );
        assert_eq!(
            bin(BinOp::Add, &Val::Sp(0), &Val::K(4), 32, [false; 2], 32),
            Val::Sp(4)
        );
        assert_eq!(
            bin(BinOp::Sub, &Val::Sp(0), &Val::K(4), 32, [false; 2], 32),
            Val::Sp(0xFFFF_FFFC)
        );
        assert_eq!(
            bin(
                BinOp::Add,
                &Val::K(0x1004),
                &Val::Top,
                32,
                [false, true],
                32
            ),
            Val::Idx(0x1004, 1)
        );
        assert_eq!(
            bin(BinOp::Add, &Val::Top, &Val::K(8), 32, [false; 2], 32),
            Val::Unk(8)
        );
        assert_eq!(
            bin(BinOp::And, &Val::Top, &Val::K(6), 16, [false; 2], 32),
            Val::of(vec![0, 2, 4, 6])
        );
        let mul = bin(BinOp::Mul, &Val::Top, &Val::K(64), 32, [false; 2], 32);
        assert_eq!(
            bin(BinOp::Add, &Val::K(0x2000), &mul, 32, [false; 2], 32),
            Val::Idx(0x2000, 64)
        );
        let r = Val::Ret(0);
        let hi = extract(&r, 16, 16, 32);
        let lo = extract(&r, 0, 16, 32);
        assert_eq!(concat(&hi, &lo, 16, 32, 32), Val::Ret(0));
        let t = Val::Tab(Tab {
            base: 0x400,
            size: 2,
            signed: false,
            add: 0,
        });
        let d0 = concat(&Val::Top, &t, 16, 32, 32);
        let w = extract(&d0, 0, 16, 32);
        let s = ext(ExtKind::Sign, &w, 16, 32, 32);
        assert_eq!(
            bin(BinOp::Add, &Val::K(0x400), &s, 32, [false, true], 32),
            Val::Tab(Tab {
                base: 0x400,
                size: 2,
                signed: true,
                add: 0x400
            })
        );
        assert_eq!(
            extract_with(&Val::Sp(0xFFFF_FFFC), 0, 1, 32, &|_| false),
            Val::K(0)
        );
        assert_eq!(Val::of((0..300).collect()), Val::Top);
    }
}
