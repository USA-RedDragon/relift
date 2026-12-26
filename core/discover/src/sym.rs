//! Path facts over one unknown: the expression of the IR a slot, a
//! memory cell, a branch condition or a jump target computes from values
//! the walk does not know (each a [`Sym`], the value a slot or a memory
//! cell held when an instruction read it). A compare sets a flag slot in
//! one instruction and a conditional branch reads it in another; the
//! branch keeps the condition on the edge it took as a constraint, and an
//! indirect jump whose target is a function of one symbol enumerates
//! exactly the values the constraints on that symbol allow, so a bounded
//! jump table reads exactly its in-bound entries. Every operation is the
//! lifter's own IR, so it knows no CPU.

use std::collections::BTreeMap;
use std::rc::Rc;

use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, CmpOp, ExtKind, UnOp, Width};

use crate::eval::Loc;

/// The most nodes an expression keeps; a larger one is forgotten.
const NODES: u16 = 512;

mod domain;

/// A value the walk does not know: what slot `n` held when the
/// instruction at `pc` read it, or for `n` from [`LOAD`] up, what that
/// instruction's load number `n - LOAD` read.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Sym {
    pub pc: u64,
    pub n: u32,
}

/// The first [`Sym::n`] of a load.
pub const LOAD: u32 = 0x1_0000;

/// An operation of an expression.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Node {
    K(u128),
    S(Sym),
    Un(UnOp, Ex),
    Bin(BinOp, Ex, Ex),
    Cmp(CmpOp, Ex, Ex),
    Sel(Ex, Ex, Ex),
    Ext(ExtKind, Ex),
    Extract(Ex, u8),
    Concat(Ex, Ex),
    /// A load of `.1` bytes, big endian when `.2`.
    Load(Ex, u8, bool),
}

/// An expression of width `w` bits.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Expr {
    pub w: u16,
    pub node: Node,
    size: u16,
    syms: Rc<[Sym]>,
}

/// A shared expression.
pub type Ex = Rc<Expr>;

fn mask(bits: u32) -> u128 {
    if bits >= 128 {
        u128::MAX
    } else {
        (1u128 << bits) - 1
    }
}

fn width(bits: u16) -> Width {
    Width::new(u32::from(bits).clamp(1, 128))
}

impl Expr {
    /// The constant `k` in `w` bits.
    #[must_use]
    pub fn k(k: u128, w: u16) -> Ex {
        Rc::new(Expr {
            w,
            node: Node::K(k & mask(u32::from(w))),
            size: 1,
            syms: Rc::from(Vec::new()),
        })
    }

    /// The symbol `s` in `w` bits.
    #[must_use]
    pub fn sym(s: Sym, w: u16) -> Ex {
        Rc::new(Expr {
            w,
            node: Node::S(s),
            size: 1,
            syms: Rc::from([s]),
        })
    }

    /// The constant it is.
    #[must_use]
    pub fn konst(&self) -> Option<u128> {
        match self.node {
            Node::K(k) => Some(k),
            _ => None,
        }
    }

    /// The symbols it reads.
    #[must_use]
    pub fn syms(&self) -> &[Sym] {
        &self.syms
    }

    /// Whether it reads a symbol of the instruction at `pc`.
    #[must_use]
    pub fn reads_pc(&self, pc: u64) -> bool {
        self.syms.iter().any(|s| s.pc == pc)
    }

    /// `node` in `w` bits, folded when it reads no symbol and no memory;
    /// `None` when it grows too large.
    #[must_use]
    pub fn mk(node: Node, w: u16) -> Option<Ex> {
        if let Node::Extract(value, lo) = &node {
            let start = u16::from(*lo);
            if start == 0 && w == value.w {
                return Some(value.clone());
            }
            if let Node::Concat(high, low) = &value.node {
                if start + w <= low.w {
                    return Self::mk(Node::Extract(low.clone(), *lo), w);
                }
                if start >= low.w {
                    return Self::mk(Node::Extract(high.clone(), (start - low.w) as u8), w);
                }
            }
        }
        let kids: &[&Ex] = match &node {
            Node::K(_) | Node::S(_) => &[],
            Node::Un(_, a) | Node::Ext(_, a) | Node::Extract(a, _) | Node::Load(a, ..) => &[a],
            Node::Bin(_, a, b) | Node::Cmp(_, a, b) | Node::Concat(a, b) => &[a, b],
            Node::Sel(c, a, b) => &[c, a, b],
        };
        let size = kids.iter().fold(1u16, |n, k| n.saturating_add(k.size));
        if size > NODES {
            return None;
        }
        let syms = if let Some(first) = kids.iter().max_by_key(|k| k.syms.len())
            && kids
                .iter()
                .all(|k| k.syms.is_empty() || k.syms == first.syms)
        {
            first.syms.clone()
        } else {
            let mut syms: Vec<Sym> = kids.iter().flat_map(|k| k.syms.iter().copied()).collect();
            syms.sort_unstable();
            syms.dedup();
            Rc::from(syms)
        };
        let e = Expr {
            w,
            node,
            size,
            syms,
        };
        if e.syms.is_empty()
            && !matches!(e.node, Node::Load(..))
            && let Some(k) = e.eval(&mut |_| None, &|_, _, _| None)
        {
            return Some(Expr::k(k, w));
        }
        Some(Rc::new(e))
    }

    /// Its value with `sym` giving each symbol and `rom` each load
    /// (address, bytes, big endian).
    pub fn eval(
        &self,
        sym: &mut dyn FnMut(Sym) -> Option<u128>,
        rom: &dyn Fn(u128, u8, bool) -> Option<u128>,
    ) -> Option<u128> {
        let m = mask(u32::from(self.w));
        let v = match &self.node {
            Node::K(k) => *k,
            Node::S(s) => sym(*s)?,
            Node::Un(op, a) => eval_un(*op, a.eval(sym, rom)?, width(self.w)),
            Node::Bin(op, a, b) => {
                eval_bin(*op, a.eval(sym, rom)?, b.eval(sym, rom)?, width(self.w))
            }
            Node::Cmp(op, a, b) => u128::from(eval_cmp(
                *op,
                a.eval(sym, rom)?,
                b.eval(sym, rom)?,
                width(a.w),
            )),
            Node::Sel(c, a, b) => {
                if c.eval(sym, rom)? != 0 {
                    a.eval(sym, rom)?
                } else {
                    b.eval(sym, rom)?
                }
            }
            Node::Ext(kind, a) => {
                let x = a.eval(sym, rom)? & mask(u32::from(a.w));
                if *kind == ExtKind::Sign && a.w > 0 && a.w < 128 && x >> (a.w - 1) & 1 == 1 {
                    x | !mask(u32::from(a.w))
                } else {
                    x
                }
            }
            Node::Extract(a, lo) => a.eval(sym, rom)? >> lo,
            Node::Concat(h, l) => {
                let lw = u32::from(l.w);
                let hv = h.eval(sym, rom)?;
                let lv = l.eval(sym, rom)? & mask(lw);
                if lw >= 128 { lv } else { (hv << lw) | lv }
            }
            Node::Load(a, n, big) => rom(a.eval(sym, rom)?, *n, *big)?,
        };
        Some(v & m)
    }

    fn demand(&self, s: Sym, d: u128, out: &mut u128) {
        if d == 0 || !self.syms.contains(&s) {
            return;
        }
        let full = mask(u32::from(self.w));
        let low = |d: u128| {
            if d == 0 {
                0
            } else {
                mask(128 - d.leading_zeros())
            }
        };
        match &self.node {
            Node::K(_) => {}
            Node::S(x) => {
                if *x == s {
                    *out |= d & full;
                }
            }
            Node::Un(UnOp::Not, a) => a.demand(s, d, out),
            Node::Un(UnOp::Neg, a) => a.demand(s, low(d), out),
            Node::Un(_, a) => a.demand(s, full, out),
            Node::Bin(op, a, b) => match op {
                BinOp::Add | BinOp::Sub | BinOp::Mul => {
                    a.demand(s, low(d), out);
                    b.demand(s, low(d), out);
                }
                BinOp::Shl | BinOp::LShr if b.konst().is_some() => {
                    let shift = b.konst().unwrap_or_default();
                    if shift < u128::from(self.w) {
                        let bits = if *op == BinOp::Shl {
                            d >> shift
                        } else {
                            d << shift
                        };
                        a.demand(s, bits & full, out);
                    }
                }
                BinOp::And => {
                    let da = b.konst().map_or(d, |k| d & k);
                    let db = a.konst().map_or(d, |k| d & k);
                    a.demand(s, da, out);
                    b.demand(s, db, out);
                }
                BinOp::Or | BinOp::Xor => {
                    a.demand(s, d, out);
                    b.demand(s, d, out);
                }
                _ => {
                    a.demand(s, mask(u32::from(a.w)), out);
                    b.demand(s, mask(u32::from(b.w)), out);
                }
            },
            Node::Cmp(_, a, b) => {
                a.demand(s, mask(u32::from(a.w)), out);
                b.demand(s, mask(u32::from(b.w)), out);
            }
            Node::Sel(c, a, b) => {
                c.demand(s, mask(u32::from(c.w)), out);
                a.demand(s, d, out);
                b.demand(s, d, out);
            }
            Node::Ext(kind, a) => {
                let aw = mask(u32::from(a.w));
                let mut da = d & aw;
                if *kind == ExtKind::Sign && d & !aw != 0 && a.w > 0 {
                    da |= 1u128 << (a.w - 1);
                }
                a.demand(s, da, out);
            }
            Node::Extract(a, lo) => a.demand(s, (d & full) << lo, out),
            Node::Concat(h, l) => {
                let lw = u32::from(l.w);
                l.demand(s, d & mask(lw), out);
                if lw < 128 {
                    h.demand(s, (d >> lw) & mask(u32::from(h.w)), out);
                }
            }
            Node::Load(a, ..) => a.demand(s, mask(u32::from(a.w)), out),
        }
    }

    /// The symbols some bit of its low `bits` bits depends on.
    #[must_use]
    pub fn live(&self, bits: u32) -> Vec<Sym> {
        let d = mask(bits.min(u32::from(self.w)));
        self.syms
            .iter()
            .copied()
            .filter(|s| {
                let mut n = 0;
                self.demand(*s, d, &mut n);
                n != 0
            })
            .collect()
    }
}

/// What the walk knows of a path beyond the abstract values: the
/// expression each slot and memory cell holds, and the branch conditions
/// the path took (condition, whether it held).
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct Facts {
    pub regs: BTreeMap<u16, Ex>,
    pub mem: BTreeMap<(Loc, u8, bool), Ex>,
    pub cons: Vec<(Ex, bool)>,
}

impl Facts {
    /// The facts both paths share.
    #[must_use]
    pub fn meet(&self, o: &Facts) -> Facts {
        Facts {
            regs: self
                .regs
                .iter()
                .filter(|(k, v)| o.regs.get(k) == Some(v))
                .map(|(k, v)| (*k, v.clone()))
                .collect(),
            mem: self
                .mem
                .iter()
                .filter(|(k, v)| o.mem.get(k) == Some(v))
                .map(|(k, v)| (*k, v.clone()))
                .collect(),
            cons: self
                .cons
                .iter()
                .filter(|c| o.cons.contains(c))
                .cloned()
                .collect(),
        }
    }

    /// Forgets every fact that reads a symbol of the instruction at `pc`,
    /// which is about to read its slots again.
    pub fn enter(&mut self, pc: u64) {
        self.regs.retain(|_, e| !e.reads_pc(pc));
        self.mem.retain(|_, e| !e.reads_pc(pc));
        self.cons.retain(|(e, _)| !e.reads_pc(pc));
    }

    /// Adds the constraint that `c` is `held`, when `c` depends on one
    /// symbol.
    pub fn constrain(&mut self, c: &Ex, held: bool) {
        if c.live(1).len() != 1 {
            return;
        }
        let k = (c.clone(), held);
        if !self.cons.contains(&k) {
            self.cons.push(k);
        }
    }

    /// Project the satisfying assignments onto exactly the bits used
    /// by the target, aborting the entire proof on any failed read.
    #[cfg(test)]
    fn bounded(
        &self,
        target: &Expr,
        rom: &dyn Fn(u128, u8, bool) -> Option<u128>,
    ) -> Option<Vec<u128>> {
        self.checked_targets(target, rom, usize::MAX, Some)
            .map(|(set, _)| set.into_iter().collect())
    }

    pub fn checked_targets<T: Ord>(
        &self,
        target: &Expr,
        rom: &dyn Fn(u128, u8, bool) -> Option<u128>,
        extent: usize,
        mut check: impl FnMut(u128) -> Option<T>,
    ) -> Option<(std::collections::BTreeSet<T>, bool)> {
        let [s] = target.live(u32::from(target.w))[..] else {
            return None;
        };
        let mut domain = domain::Domain::default();
        let mut root = 1;
        let mut constrained = false;
        for (c, held) in &self.cons {
            if c.live(1) == [s] {
                root = domain.constrain(root, c, *held, s)?;
                constrained = true;
            }
        }
        let mut bits = 0;
        target.demand(s, mask(u32::from(target.w)), &mut bits);
        if !constrained && s.n < LOAD {
            return None;
        }
        let root = domain.project(root, bits);
        if !domain.fits(root, bits, extent) {
            return None;
        }
        let mut nonzero = 0u128;
        let mut values = std::collections::BTreeSet::new();
        domain.visit(root, bits, 0, &mut |v| {
            nonzero += u128::from(v != 0);
            values.insert(check(
                target.eval(&mut |x| Some(if x == s { v } else { 0 }), rom)?,
            )?);
            Some(())
        })?;
        let width_only = s.n >= LOAD && nonzero == mask(bits.count_ones());
        (!values.is_empty()).then_some((values, !constrained || width_only))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s() -> Sym {
        Sym { pc: 0x100, n: 0 }
    }

    fn cmp(op: CmpOp, a: &Ex, k: u128) -> Ex {
        Expr::mk(Node::Cmp(op, a.clone(), Expr::k(k, a.w)), 1).expect("small")
    }

    #[test]
    fn an_unsigned_bound_gives_the_indices_below_it() {
        let x = Expr::sym(s(), 32);
        let lo = Expr::mk(Node::Extract(x, 0), 16).expect("small");
        let mut f = Facts::default();
        f.constrain(&cmp(CmpOp::Ult, &lo, 5), true);
        let t = Expr::mk(Node::Bin(BinOp::Add, lo.clone(), Expr::k(0x100, 16)), 16).expect("small");
        let got = f.bounded(&t, &|_, _, _| None).expect("bounded");
        assert_eq!(got, vec![0x100, 0x101, 0x102, 0x103, 0x104]);
    }

    #[test]
    fn a_signed_bound_needs_a_lower_check_too() {
        let x = Expr::sym(s(), 32);
        let mut f = Facts::default();
        f.constrain(&cmp(CmpOp::Sle, &x, 3), true);
        let t = Expr::mk(Node::Bin(BinOp::Add, x.clone(), Expr::k(0x100, 32)), 32).expect("small");
        let load = Expr::mk(Node::Load(t.clone(), 1, false), 8).expect("load");
        assert_eq!(
            f.bounded(&load, &|a, _, _| (0x100..0x104).contains(&a).then_some(a)),
            None
        );
        f.constrain(&cmp(CmpOp::Slt, &x, 0), false);
        let got = f.bounded(&t, &|_, _, _| None).expect("bounded");
        assert_eq!(got, vec![0x100, 0x101, 0x102, 0x103]);
    }

    #[test]
    fn a_symbol_no_bit_depends_on_is_ignored() {
        let x = Expr::sym(s(), 32);
        let hi = Expr::sym(Sym { pc: 0x102, n: 1 }, 32);
        let keep =
            Expr::mk(Node::Bin(BinOp::And, hi, Expr::k(0xFFFF_0000, 32)), 32).expect("small");
        let lo =
            Expr::mk(Node::Bin(BinOp::And, x.clone(), Expr::k(0xFFFF, 32)), 32).expect("small");
        let d0 = Expr::mk(Node::Bin(BinOp::Or, keep, lo), 32).expect("small");
        let w = Expr::mk(Node::Extract(d0, 0), 16).expect("small");
        let mut f = Facts::default();
        f.constrain(&cmp(CmpOp::Ule, &w, 2), true);
        let got = f.bounded(&w, &|_, _, _| None).expect("bounded");
        assert_eq!(got, vec![0, 1, 2]);
    }

    #[test]
    fn two_symbols_or_no_constraint_give_nothing() {
        let x = Expr::sym(s(), 8);
        let y = Expr::sym(Sym { pc: 0x102, n: 1 }, 8);
        let mut f = Facts::default();
        f.constrain(&cmp(CmpOp::Ult, &x, 4), true);
        let t = Expr::mk(Node::Bin(BinOp::Add, x.clone(), y), 8).expect("small");
        assert_eq!(f.bounded(&t, &|_, _, _| None), None);
        assert_eq!(Facts::default().bounded(&x, &|_, _, _| None), None);
    }

    #[test]
    fn sparse_wide_bounds_never_drop_values_between_probes() {
        let x = Expr::sym(s(), 32);
        let m =
            Expr::mk(Node::Bin(BinOp::And, x.clone(), Expr::k(!0x41001, 32)), 32).expect("mask");
        let mut f = Facts::default();
        f.constrain(&cmp(CmpOp::Eq, &m, 0), true);
        assert_eq!(
            f.bounded(&x, &|_, _, _| None),
            Some(vec![0, 1, 4096, 4097, 262144, 262145, 266240, 266241])
        );
    }

    #[test]
    fn oversized_many_to_one_domains_and_failed_targets_stop_the_walk() {
        let x = Expr::sym(s(), 32);
        let mut f = Facts::default();
        f.constrain(&cmp(CmpOp::Ne, &x, 0), true);
        let same = Expr::mk(Node::Bin(BinOp::Sub, x.clone(), x.clone()), 32).expect("small");
        let mut visits = 0;
        assert_eq!(
            f.checked_targets(&same, &|_, _, _| None, 32768, |v| {
                visits += 1;
                Some(v)
            }),
            None
        );
        assert_eq!(visits, 0);
        f.constrain(&cmp(CmpOp::Ult, &x, 33), true);
        assert_eq!(
            f.checked_targets(&x, &|_, _, _| None, 32, |_| {
                visits += 1;
                None::<u32>
            }),
            None
        );
        assert_eq!(visits, 1);
    }

    #[test]
    fn predicates_match_brute_force() {
        for w in 1..=6 {
            let x = Expr::sym(s(), w);
            let limit = 1u128 << w;
            for k in 0..limit {
                for op in [
                    CmpOp::Eq,
                    CmpOp::Ne,
                    CmpOp::Ult,
                    CmpOp::Ule,
                    CmpOp::Slt,
                    CmpOp::Sle,
                ] {
                    for held in [true, false] {
                        let mut f = Facts::default();
                        f.constrain(&cmp(op, &x, k), held);
                        let want: Vec<_> = (0..limit)
                            .filter(|v| eval_cmp(op, *v, k, width(w)) == held)
                            .collect();
                        assert_eq!(f.bounded(&x, &|_, _, _| None).unwrap_or_default(), want);
                    }
                }
            }
        }
    }
}
