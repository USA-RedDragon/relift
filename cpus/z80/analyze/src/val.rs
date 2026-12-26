use std::rc::Rc;

use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, CmpOp, ExtKind, UnOp, Width};

pub(crate) const SET_MAX: usize = 256;

const PAIRS_MAX: usize = 4096;

#[derive(Clone, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
/// An abstract value: a known constant, a small set, any value, or none (unreachable).
pub enum Abs {
    K(u32),
    S(Rc<[u32]>),
    T,
    B,
}

impl Abs {
    /// The value that is exactly one of `v`.
    pub fn of(mut v: Vec<u32>) -> Abs {
        v.sort_unstable();
        v.dedup();
        match v.len() {
            0 => Abs::B,
            1 => Abs::K(v[0]),
            n if n > SET_MAX => Abs::T,
            _ => Abs::S(v.into()),
        }
    }

    pub(crate) fn elems(&self) -> Option<Vec<u32>> {
        match self {
            Abs::K(k) => Some(vec![*k]),
            Abs::S(s) => Some(s.to_vec()),
            Abs::T => None,
            Abs::B => Some(Vec::new()),
        }
    }

    /// The constant, when known.
    pub fn k(&self) -> Option<u32> {
        match self {
            Abs::K(k) => Some(*k),
            _ => None,
        }
    }

    pub(crate) fn is_set(&self) -> bool {
        matches!(self, Abs::S(_))
    }

    pub(crate) fn join(&self, o: &Abs) -> Abs {
        if self == o {
            return self.clone();
        }
        match (self.elems(), o.elems()) {
            (Some(mut a), Some(b)) => {
                a.extend(b);
                Abs::of(a)
            }
            _ => Abs::T,
        }
    }

    pub(crate) fn widen(&self, o: &Abs) -> Abs {
        if *self == Abs::B {
            return o.clone();
        }
        if *o == Abs::B {
            return self.clone();
        }
        if self == o { self.clone() } else { Abs::T }
    }
}

fn mask(w: Width) -> u32 {
    let b = w.bits();
    if b >= 32 { u32::MAX } else { (1u32 << b) - 1 }
}

pub(crate) fn bin_same(op: BinOp, a: &Abs, w: Width) -> Abs {
    lift(&[a], &|x| {
        eval_bin(op, u128::from(x[0]), u128::from(x[0]), w) as u32 & mask(w)
    })
}

fn lift(args: &[&Abs], f: &dyn Fn(&[u32]) -> u32) -> Abs {
    if args.iter().any(|a| matches!(a, Abs::B)) {
        return Abs::B;
    }
    if args.len() <= 3 && args.iter().all(|a| matches!(a, Abs::K(_))) {
        let mut k = [0u32; 3];
        for (i, a) in args.iter().enumerate() {
            if let Abs::K(x) = a {
                k[i] = *x;
            }
        }
        return Abs::K(f(&k[..args.len()]));
    }
    if args.iter().any(|a| matches!(a, Abs::T)) {
        return Abs::T;
    }
    let mut sets = Vec::with_capacity(args.len());
    let mut n = 1usize;
    for a in args {
        let Some(e) = a.elems() else {
            return Abs::T;
        };
        n = n.saturating_mul(e.len());
        if n > PAIRS_MAX {
            return Abs::T;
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
                return Abs::of(out);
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

pub(crate) fn un(op: UnOp, a: &Abs, w: Width) -> Abs {
    lift(&[a], &|v| eval_un(op, u128::from(v[0]), w) as u32 & mask(w))
}

const MASK_BITS: u32 = 6;

fn submasks(mask: u32) -> Abs {
    let mut out = vec![0u32];
    let mut s = mask;
    while s != 0 {
        out.push(s);
        s = (s - 1) & mask;
    }
    Abs::of(out)
}

pub(crate) fn bin(op: BinOp, a: &Abs, b: &Abs, w: Width) -> Abs {
    let zero = Abs::K(0);
    if op == BinOp::And && (*a == zero || *b == zero) {
        return zero;
    }
    if op == BinOp::And {
        match (a, b) {
            (Abs::T, Abs::K(m)) | (Abs::K(m), Abs::T)
                if (m & mask(w)).count_ones() <= MASK_BITS =>
            {
                return submasks(m & mask(w));
            }
            _ => {}
        }
    }
    lift(&[a, b], &|v| {
        eval_bin(op, u128::from(v[0]), u128::from(v[1]), w) as u32 & mask(w)
    })
}

pub(crate) fn cmp(op: CmpOp, a: &Abs, b: &Abs, w: Width) -> Abs {
    lift(&[a, b], &|v| {
        u32::from(eval_cmp(op, u128::from(v[0]), u128::from(v[1]), w))
    })
}

pub(crate) fn select(c: &Abs, a: &Abs, b: &Abs) -> Abs {
    match c {
        Abs::B => Abs::B,
        Abs::K(1) => a.clone(),
        Abs::K(_) => b.clone(),
        _ => a.join(b),
    }
}

pub(crate) fn ext(kind: ExtKind, a: &Abs, from: Width, to: Width) -> Abs {
    lift(&[a], &|v| {
        let x = v[0] & mask(from);
        let fb = from.bits();
        let r = match kind {
            ExtKind::Zero => x,
            ExtKind::Sign if fb < 32 && x >> (fb - 1) & 1 == 1 => x | !mask(from),
            ExtKind::Sign => x,
        };
        r & mask(to)
    })
}

pub(crate) fn extract(a: &Abs, lo: u8, w: Width) -> Abs {
    lift(&[a], &|v| (v[0] >> lo) & mask(w))
}

pub(crate) fn concat(hi: &Abs, lo: &Abs, lo_w: Width, w: Width) -> Abs {
    lift(&[hi, lo], &|v| {
        ((v[0] << lo_w.bits()) | (v[1] & mask(lo_w))) & mask(w)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sets() {
        let a = Abs::of(vec![1, 2]);
        let b = Abs::of(vec![10, 20]);
        assert_eq!(
            bin(BinOp::Add, &a, &b, Width::W8),
            Abs::of(vec![11, 12, 21, 22])
        );
        assert_eq!(bin(BinOp::Add, &a, &Abs::T, Width::W8), Abs::T);
        assert_eq!(bin(BinOp::And, &Abs::T, &Abs::K(0), Width::W8), Abs::K(0));
        assert_eq!(Abs::of((0..300).collect()), Abs::T);
        assert_eq!(Abs::K(3).join(&Abs::K(4)), Abs::of(vec![3, 4]));
        assert_eq!(Abs::K(3).widen(&Abs::K(4)), Abs::T);
        assert_eq!(
            bin(BinOp::And, &Abs::T, &Abs::K(0x81), Width::W8),
            Abs::of(vec![0, 1, 0x80, 0x81])
        );
        assert_eq!(
            bin_same(BinOp::Add, &Abs::of(vec![1, 2]), Width::W8),
            Abs::of(vec![2, 4])
        );
        assert_eq!(
            concat(&Abs::K(0x12), &Abs::K(0x34), Width::W8, Width::W16),
            Abs::K(0x1234)
        );
        assert_eq!(
            ext(ExtKind::Sign, &Abs::K(0xFE), Width::W8, Width::W16),
            Abs::K(0xFFFE)
        );
    }
}
