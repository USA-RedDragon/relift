//! The value domain: a known constant, a small set of constants, a value
//! with some bits known, or any value.

use std::collections::BTreeSet;
use std::rc::Rc;

use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Inst, Next, Op, UnOp, Value, Width};

/// How a block ended.
#[derive(Clone, Debug)]
pub enum Exit {
    /// At this address.
    To(u64),
    /// At one of two addresses, the condition unknown.
    Select {
        /// When the condition holds.
        taken: u64,
        /// When it does not.
        not_taken: u64,
    },
    /// At a computed address.
    Dyn(Abs),
}

impl Exit {
    /// Resolve a block exit from the abstract values of its instructions.
    #[inline]
    #[must_use]
    pub fn resolve(next: &Next, vals: &[Abs]) -> Self {
        match *next {
            Next::Const(t) => Exit::To(t),
            Next::Select {
                cond,
                taken,
                not_taken,
            } => match vals[cond.index()] {
                Abs::K(0) => Exit::To(not_taken),
                Abs::K(_) => Exit::To(taken),
                _ => Exit::Select { taken, not_taken },
            },
            Next::Dynamic(x) => match &vals[x.index()] {
                Abs::K(t) => Exit::To(*t),
                o => Exit::Dyn(o.clone()),
            },
        }
    }
}

/// The most elements a set holds before it becomes known bits.
pub const SET_MAX: usize = 512;

/// An abstract value of up to 64 bits.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Abs {
    /// One value.
    K(u64),
    /// One of these values (two or more, at most [`SET_MAX`]).
    S(Rc<BTreeSet<u64>>),
    /// The bits set in the mask are known to be those of the value.
    B(u64, u64),
    /// `(lo + i) & m` for every `i` from 0 to `len`: a range that may wrap
    /// at the mask `m` (a mask of low bits).
    R(u64, u64, u64),
    /// Any value.
    T,
}

fn ones(n: u32) -> u64 {
    if n >= 64 { u64::MAX } else { (1u64 << n) - 1 }
}

impl Abs {
    /// The set of `vals`: [`Abs::K`] for one, the common bits for too
    /// many, [`Abs::T`] for none.
    #[must_use]
    pub fn of(vals: impl IntoIterator<Item = u64>) -> Abs {
        let mut s = BTreeSet::new();
        let mut first = None;
        let mut diff = 0u64;
        for v in vals {
            let f = *first.get_or_insert(v);
            diff |= v ^ f;
            if s.len() <= SET_MAX {
                s.insert(v);
            }
        }
        match (s.len(), first) {
            (0, _) | (_, None) => Abs::T,
            (1, Some(f)) => Abs::K(f),
            (n, Some(f)) if n > SET_MAX => Abs::bits(!diff, f),
            _ => Abs::S(Rc::new(s)),
        }
    }

    /// The value whose bits in `mask` are those of `bits`.
    #[must_use]
    pub fn bits(mask: u64, bits: u64) -> Abs {
        match mask {
            u64::MAX => Abs::K(bits),
            0 => Abs::T,
            m => Abs::B(m, bits & m),
        }
    }

    /// The known bits: (mask, bits).
    #[must_use]
    pub fn known(&self) -> (u64, u64) {
        match self {
            Abs::K(v) => (u64::MAX, *v),
            Abs::S(s) => {
                let f = *s.iter().next().unwrap_or(&0);
                let diff = s.iter().fold(0, |d, v| d | (v ^ f));
                (!diff, f & !diff)
            }
            Abs::B(m, b) => (*m, *b),
            Abs::R(lo, len, m) => match lo.checked_add(*len) {
                Some(hi) if hi <= *m => {
                    let diff = lo ^ hi;
                    let low = if diff == 0 {
                        0
                    } else {
                        ones(64 - diff.leading_zeros())
                    };
                    (!low, lo & !low)
                }
                _ => (!m, 0),
            },
            Abs::T => (0, 0),
        }
    }

    /// The range `lo..=lo + len` (wrapping at `m`) holding every value of
    /// width mask `m`.
    #[must_use]
    pub fn range(&self, m: u64) -> (u64, u64) {
        match self {
            Abs::R(lo, len, rm) if *rm == m => (*lo, *len),
            Abs::K(v) => (v & m, 0),
            o => {
                let (km, kb) = o.known();
                let lo = kb & m;
                (lo, (lo | (!km & m)) - lo)
            }
        }
    }

    /// The range `lo..=lo + len` at mask `m`, or the known bits when it is
    /// wide.
    #[must_use]
    pub fn ranged(lo: u64, len: u64, m: u64) -> Abs {
        if len == 0 {
            return Abs::K(lo & m);
        }
        if len >= m {
            return Abs::bits(!m, 0);
        }
        if len < 64 {
            return Abs::of((0..=len).map(|i| lo.wrapping_add(i) & m));
        }
        Abs::R(lo & m, len, m)
    }

    /// `self + o` at width mask `m`.
    #[must_use]
    pub fn add(&self, o: &Abs, m: u64) -> Abs {
        if let Some(v) = self.exact2(o, |a, b| a.wrapping_add(b) & m) {
            return v;
        }
        let ((la, na), (lb, nb)) = (self.range(m), o.range(m));
        match na.checked_add(nb) {
            Some(n) if n < m => Abs::ranged(la.wrapping_add(lb), n, m),
            _ => Abs::bits(!m, 0),
        }
    }

    /// `self - o` at width mask `m`.
    #[must_use]
    pub fn sub(&self, o: &Abs, m: u64) -> Abs {
        if let Some(v) = self.exact2(o, |a, b| a.wrapping_sub(b) & m) {
            return v;
        }
        let ((la, na), (lb, nb)) = (self.range(m), o.range(m));
        match na.checked_add(nb) {
            Some(n) if n < m => Abs::ranged(la.wrapping_sub(lb.wrapping_add(nb)), n, m),
            _ => Abs::bits(!m, 0),
        }
    }

    /// The value of width mask `from` sign-extended to width mask `to`.
    #[must_use]
    pub fn sext(&self, from: u64, to: u64) -> Abs {
        let ext = |v: u64| {
            let s = 64 - (64 - from.leading_zeros());
            ((((v & from) << s) as i64 >> s) as u64) & to
        };
        if self.elems().is_some() {
            return self.map(ext);
        }
        let (lo, len) = self.range(from);
        let sign = (from >> 1) + 1;
        if len >= from {
            return Abs::ranged(ext(sign), from, to);
        }
        let crosses = [sign, sign + from + 1]
            .iter()
            .any(|t| lo < *t && *t <= lo + len);
        if crosses {
            return Abs::ranged(ext(sign), from, to);
        }
        Abs::ranged(ext(lo), len, to)
    }

    fn range_mask(&self) -> Option<u64> {
        match self {
            Abs::R(lo, len, m) if lo + len <= *m => Some(*m),
            _ => None,
        }
    }

    /// The addresses of a range of at most `max` values, when it is one.
    #[must_use]
    pub fn small_range(&self, max: u64) -> Option<Vec<u64>> {
        match self {
            Abs::R(lo, len, m) if *len < max => {
                Some((0..=*len).map(|i| lo.wrapping_add(i) & m).collect())
            }
            _ => None,
        }
    }

    /// The constant, when there is one.
    #[must_use]
    pub fn k(&self) -> Option<u64> {
        match self {
            Abs::K(v) => Some(*v),
            _ => None,
        }
    }

    /// The values, when they are known.
    #[must_use]
    pub fn elems(&self) -> Option<Vec<u64>> {
        match self {
            Abs::K(v) => Some(vec![*v]),
            Abs::S(s) => Some(s.iter().copied().collect()),
            Abs::B(..) | Abs::R(..) | Abs::T => None,
        }
    }

    /// How many values, when they are known.
    #[must_use]
    pub fn count(&self) -> Option<usize> {
        match self {
            Abs::K(_) => Some(1),
            Abs::S(s) => Some(s.len()),
            Abs::B(..) | Abs::R(..) | Abs::T => None,
        }
    }

    /// The least value holding both.
    #[must_use]
    pub fn join(&self, o: &Abs) -> Abs {
        if self == o {
            return self.clone();
        }
        match (self.elems(), o.elems()) {
            (Some(a), Some(b)) => Abs::of(a.into_iter().chain(b)),
            _ => {
                let ((ma, ba), (mb, bb)) = (self.known(), o.known());
                let m = ma & mb & !(ba ^ bb);
                Abs::bits(m, ba)
            }
        }
    }

    /// The value with only the bits of `m` kept (the others zero).
    #[must_use]
    pub fn masked(&self, m: u64) -> Abs {
        match self {
            Abs::K(v) => Abs::K(v & m),
            Abs::S(s) => Abs::of(s.iter().map(|v| v & m)),
            Abs::R(..) if self.range_mask().is_some_and(|rm| rm & m == rm) => self.clone(),
            Abs::R(lo, len, rm) if m & rm == m && (m.wrapping_add(1)).is_power_of_two() => {
                if lo + len <= *rm || *rm == m {
                    if *len >= m {
                        Abs::bits(!m, 0)
                    } else {
                        Abs::R(lo & m, *len, m)
                    }
                } else {
                    Abs::bits(!m, 0)
                }
            }
            o => {
                let (km, kb) = o.known();
                Abs::bits(km | !m, kb & m)
            }
        }
    }

    /// Each value through `f`.
    #[must_use]
    pub fn map(&self, f: impl Fn(u64) -> u64) -> Abs {
        match self {
            Abs::K(v) => Abs::K(f(*v)),
            Abs::S(s) => Abs::of(s.iter().map(|v| f(*v))),
            Abs::B(..) | Abs::R(..) | Abs::T => Abs::T,
        }
    }

    /// Every pair of values through `f`, when there are few enough pairs.
    #[must_use]
    pub fn map2(&self, o: &Abs, f: impl Fn(u64, u64) -> u64) -> Abs {
        match (self, o) {
            (Abs::K(a), Abs::K(b)) => Abs::K(f(*a, *b)),
            _ => match (self.elems(), o.elems()) {
                (Some(a), Some(b)) if a.len() * b.len() <= SET_MAX * 8 => {
                    Abs::of(a.iter().flat_map(|x| b.iter().map(|y| f(*x, *y))))
                }
                _ => Abs::T,
            },
        }
    }

    /// `self & o`.
    #[must_use]
    pub fn and(&self, o: &Abs) -> Abs {
        if let Some(v) = self.exact2(o, |a, b| a & b) {
            return v;
        }
        let ((ma, ba), (mb, bb)) = (self.known(), o.known());
        let zero = (ma & !ba) | (mb & !bb);
        let one = ma & mb & ba & bb;
        Abs::bits(zero | one, one)
    }

    /// `self | o`.
    #[must_use]
    pub fn or(&self, o: &Abs) -> Abs {
        if let Some(v) = self.exact2(o, |a, b| a | b) {
            return v;
        }
        let ((ma, ba), (mb, bb)) = (self.known(), o.known());
        let one = (ma & ba) | (mb & bb);
        let zero = ma & mb & !ba & !bb;
        Abs::bits(zero | one, one)
    }

    /// `self ^ o`.
    #[must_use]
    pub fn xor(&self, o: &Abs) -> Abs {
        if let Some(v) = self.exact2(o, |a, b| a ^ b) {
            return v;
        }
        let ((ma, ba), (mb, bb)) = (self.known(), o.known());
        Abs::bits(ma & mb, ba ^ bb)
    }

    /// `self << s`, `s` below 64.
    #[must_use]
    pub fn shl(&self, s: u32) -> Abs {
        if self.elems().is_some() {
            return self.map(|v| v << s);
        }
        let (m, b) = self.known();
        Abs::bits((m << s) | ones(s), b << s)
    }

    /// `self >> s`, `s` below 64.
    #[must_use]
    pub fn shr(&self, s: u32) -> Abs {
        if s == 0 {
            return self.clone();
        }
        if self.elems().is_some() {
            return self.map(|v| v >> s);
        }
        let (m, b) = self.known();
        Abs::bits((m >> s) | !(u64::MAX >> s), b >> s)
    }

    fn exact2(&self, o: &Abs, f: impl Fn(u64, u64) -> u64) -> Option<Abs> {
        match (self.elems(), o.elems()) {
            (Some(a), Some(b)) if a.len() * b.len() <= SET_MAX * 8 => {
                Some(Abs::of(a.iter().flat_map(|x| b.iter().map(|y| f(*x, *y)))))
            }
            _ => None,
        }
    }
}

fn width_of(b: &Block, v: Value) -> Width {
    b.width_of(v).unwrap_or(Width::W1)
}

/// Low bits representable in a word of the given width.
#[must_use]
pub fn mask(w: Width) -> u64 {
    if w.bits() >= 64 {
        u64::MAX
    } else {
        (1u64 << w.bits()) - 1
    }
}

/// Evaluate a non-memory operation from the block's preceding values.
/// The caller handles guest state and decides which wide operations it supports.
#[must_use]
#[inline]
pub fn eval(b: &Block, inst: &Inst, vals: &[Abs]) -> Abs {
    let width = inst.width.unwrap_or(Width::W1);
    let m = mask(width);
    let v = |x: Value| &vals[x.index()];
    match &inst.op {
        Op::Const(c) => {
            let k = c.get();
            if k > u128::from(u64::MAX) {
                Abs::T
            } else {
                Abs::K(k as u64 & m)
            }
        }
        Op::Un(UnOp::Not, a) => v(*a).xor(&Abs::K(u64::MAX)).masked(m),
        Op::Un(op, a) => v(*a).map(|x| eval_un(*op, u128::from(x), width) as u64),
        Op::Bin(BinOp::And, a, c) => v(*a).and(v(*c)).masked(m),
        Op::Bin(BinOp::Or, a, c) => v(*a).or(v(*c)).masked(m),
        Op::Bin(BinOp::Xor, a, c) => v(*a).xor(v(*c)).masked(m),
        Op::Bin(op @ (BinOp::Shl | BinOp::LShr), a, c)
            if v(*a).elems().is_none() && v(*c).k().is_some() =>
        {
            let n = v(*c).k().unwrap_or(0);
            if n >= u64::from(width.bits()) {
                Abs::K(0)
            } else if *op == BinOp::Shl {
                v(*a).shl(n as u32).masked(m)
            } else {
                v(*a).masked(m).shr(n as u32)
            }
        }
        Op::Bin(BinOp::Add, a, c) => v(*a).add(v(*c), m),
        Op::Bin(BinOp::Sub, a, c) => v(*a).sub(v(*c), m),
        Op::Bin(op, a, c) => v(*a).map2(v(*c), |x, y| {
            eval_bin(*op, u128::from(x), u128::from(y), width) as u64
        }),
        Op::Cmp(op, a, c) => {
            let aw = width_of(b, *a);
            v(*a).map2(v(*c), |x, y| {
                u64::from(eval_cmp(*op, u128::from(x), u128::from(y), aw))
            })
        }
        Op::Select(c, a, e) => match v(*c) {
            Abs::K(0) => v(*e).clone(),
            Abs::K(_) => v(*a).clone(),
            _ => v(*a).join(v(*e)),
        },
        Op::Ext(kind, a) => {
            let aw = width_of(b, *a);
            match kind {
                ExtKind::Zero => v(*a).masked(mask(aw)),
                ExtKind::Sign => v(*a).sext(mask(aw), m),
            }
        }
        Op::Extract(a, lo) => v(*a).shr(u32::from(*lo)).masked(m),
        Op::Concat(h, l) => {
            let lw = width_of(b, *l).bits();
            v(*h)
                .masked(mask(width_of(b, *h)))
                .shl(lw)
                .or(&v(*l).masked(mask(width_of(b, *l))))
                .masked(m)
        }
        Op::Tick(_)
        | Op::TickIf(..)
        | Op::Sync
        | Op::Fence(_)
        | Op::ClearExclusive
        | Op::Guard(..) => Abs::K(0),
        _ => Abs::T,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sets_join_and_grow_to_known_bits() {
        assert_eq!(Abs::of([3]), Abs::K(3));
        assert_eq!(Abs::K(1).join(&Abs::K(2)).count(), Some(2));
        assert_eq!(Abs::K(1).join(&Abs::T), Abs::T);
        assert_eq!(
            Abs::of(0..=SET_MAX as u64),
            Abs::bits(!0x3FF, 0),
            "the common bits of too many values"
        );
        assert_eq!(
            Abs::of([1, 2]).map2(&Abs::K(10), |a, b| a + b),
            Abs::of([11, 12])
        );
    }

    #[test]
    fn a_table_index_from_a_signed_byte_stays_in_a_range() {
        let w = Abs::T.masked(0xFF);
        let idx = w.sext(0xFF, 0xFFFF_FFFF);
        let addr = Abs::K(0xFF_FE00).add(&idx, 0xFFFF_FFFF).masked(0xFF_FFFF);
        assert_eq!(addr, Abs::R(0xFF_FD80, 0xFF, 0xFF_FFFF));
        assert_eq!(addr.known(), (!0x3FF, 0xFF_FC00));
        assert_eq!(
            Abs::K(0x20_0000).add(&Abs::T.masked(0xF), 0xFFFF_FFFF),
            Abs::of(0x20_0000..0x20_0010)
        );
    }

    #[test]
    fn a_byte_written_into_an_unknown_register_stays_known() {
        let reg = Abs::T.masked(0xFFFF_FFFF);
        let high = reg.and(&Abs::K(0xFFFF_FF00));
        let merged = high.or(&Abs::K(0x05));
        assert_eq!(merged.masked(0xFF), Abs::K(0x05));
        assert_eq!(merged.shr(8).masked(0xFF).k(), None);
        assert_eq!(merged.shl(2).masked(0xFF), Abs::K(0x14));
    }
}
