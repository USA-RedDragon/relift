//! A guard is a union of disjoint bit cubes. Each decision fixes one
//! source bit, most significant first. Equal suffixes share a node; OR
//! across a discarded bit projects it out without sampling either side.

use std::collections::HashMap;

use super::{BinOp, CmpOp, Expr, ExtKind, Node, Sym, UnOp};

const GRAPH_SPACE: usize = 1 << 16;
type Id = usize;
type Word = Vec<Id>;

#[test]
fn complex_guards_exhaust_graph_storage_without_proving_a_subset() {
    let s = Sym { pc: 0, n: 0 };
    let x = Expr::sym(s, 64);
    let lo = Expr::mk(Node::Extract(x.clone(), 0), 32).expect("lo");
    let hi = Expr::mk(Node::Extract(x.clone(), 32), 32).expect("hi");
    let swapped = Expr::mk(Node::Concat(lo, hi), 64).expect("swap");
    let bit = Expr::mk(Node::Extract(x.clone(), 1), 1).expect("bit");
    for op in [BinOp::Add, BinOp::Sub] {
        let sum = Expr::mk(Node::Bin(op, x.clone(), swapped.clone()), 64).expect("sum");
        let sel = Expr::mk(Node::Sel(bit.clone(), sum, x.clone()), 64).expect("sel");
        let nested = Expr::mk(Node::Sel(bit.clone(), sel, swapped.clone()), 64).expect("nested");
        let mut g = Domain::default();
        assert!(g.word(&nested, s).is_none());
        eprintln!("{op:?} nodes={} cache={}", g.nodes.len(), g.cache.len());
        assert_eq!(g.nodes.len() + g.cache.len(), GRAPH_SPACE);
        assert!(!g.fits(1, 1, 2));
    }
}

#[derive(Default)]
pub(super) struct Domain {
    exhausted: bool,
    nodes: Vec<(u128, Id, Id)>,
    unique: HashMap<(u128, Id, Id), Id>,
    cache: HashMap<(Id, Id, Id), Id>,
}

impl Domain {
    fn full(&mut self) -> bool {
        self.exhausted |= self.nodes.len() + self.cache.len() >= GRAPH_SPACE;
        self.exhausted
    }

    fn node(&mut self, bit: u128, lo: Id, hi: Id) -> Id {
        if self.full() {
            return 0;
        }
        if lo == hi {
            return lo;
        }
        let key = (bit, lo, hi);
        *self.unique.entry(key).or_insert_with(|| {
            self.nodes.push(key);
            self.nodes.len() + 1
        })
    }

    fn split(&self, id: Id) -> (u128, Id, Id) {
        if id < 2 {
            (0, id, id)
        } else {
            self.nodes[id - 2]
        }
    }

    fn select(&mut self, c: Id, t: Id, f: Id) -> Id {
        if self.full() {
            return 0;
        }
        if c == 0 || t == f {
            return f;
        }
        if c == 1 {
            return t;
        }
        if (t, f) == (1, 0) {
            return c;
        }
        if let Some(&id) = self.cache.get(&(c, t, f)) {
            return id;
        }
        let bit = [c, t, f]
            .map(|v| self.split(v).0)
            .into_iter()
            .max()
            .unwrap_or(0);
        let [(cl, ch), (tl, th), (fl, fh)] = [c, t, f].map(|id| {
            let (b, l, h) = self.split(id);
            if b == bit { (l, h) } else { (id, id) }
        });
        let lo = self.select(cl, tl, fl);
        let hi = self.select(ch, th, fh);
        let id = self.node(bit, lo, hi);
        if self.full() {
            return 0;
        }
        self.cache.insert((c, t, f), id);
        id
    }

    fn xor(&mut self, a: Id, b: Id) -> Id {
        let inv = self.select(b, 0, 1);
        self.select(a, inv, b)
    }

    fn word(&mut self, e: &Expr, s: Sym) -> Option<Word> {
        let n = usize::from(e.w);
        let result = match &e.node {
            Node::K(k) => (0..n).map(|i| ((k >> i) & 1) as Id).collect(),
            Node::S(x) if *x == s => (0..n).map(|i| self.node(1 << i, 0, 1)).collect(),
            Node::S(_) => vec![0; n],
            Node::Extract(x, lo) => self
                .word(x, s)?
                .into_iter()
                .skip(usize::from(*lo))
                .take(n)
                .collect(),
            Node::Ext(k, x) => {
                let mut a = self.word(x, s)?;
                let fill = if *k == ExtKind::Sign { *a.last()? } else { 0 };
                a.resize(n, fill);
                a
            }
            Node::Concat(h, l) => {
                let mut a = self.word(l, s)?;
                a.extend(self.word(h, s)?);
                a
            }
            Node::Un(UnOp::Not, x) => self
                .word(x, s)?
                .into_iter()
                .map(|v| self.select(v, 0, 1))
                .collect(),
            Node::Sel(c, t, f) => {
                let c = self.word(c, s)?[0];
                self.word(t, s)?
                    .into_iter()
                    .zip(self.word(f, s)?)
                    .map(|(a, b)| self.select(c, a, b))
                    .collect()
            }
            Node::Cmp(op, x, y) => {
                let mut a = self.word(x, s)?;
                let mut b = self.word(y, s)?;
                if matches!(op, CmpOp::Sle | CmpOp::Slt) {
                    for v in [&mut a, &mut b] {
                        let sign = v.last_mut()?;
                        *sign = self.select(*sign, 0, 1);
                    }
                }
                let mut acc = usize::from(matches!(op, CmpOp::Eq | CmpOp::Ule | CmpOp::Sle));
                for (l, r) in a.into_iter().zip(b) {
                    let different = self.xor(l, r);
                    let when_different = match op {
                        CmpOp::Eq => 0,
                        CmpOp::Ne => 1,
                        _ => r,
                    };
                    acc = self.select(different, when_different, acc);
                }
                vec![acc]
            }
            Node::Bin(op, x, y) => {
                let a = self.word(x, s)?;
                let b = self.word(y, s)?;
                let mut carry = usize::from(*op == BinOp::Sub);
                let mut out = Vec::with_capacity(n);
                for (l, r) in a.into_iter().zip(b) {
                    out.push(match op {
                        BinOp::And => self.select(l, r, 0),
                        BinOp::Or => self.select(l, 1, r),
                        BinOp::Xor => self.xor(l, r),
                        BinOp::Add | BinOp::Sub => {
                            let r = if *op == BinOp::Sub {
                                self.select(r, 0, 1)
                            } else {
                                r
                            };
                            let p = self.xor(l, r);
                            let sum = self.xor(p, carry);
                            carry = self.select(p, carry, l);
                            sum
                        }
                        _ => return None,
                    });
                }
                out
            }
            _ => return None,
        };
        (!self.exhausted && result.len() == n).then_some(result)
    }

    pub(super) fn constrain(&mut self, root: Id, c: &Expr, held: bool, s: Sym) -> Option<Id> {
        let id = self.word(c, s)?[0];
        Some(if held {
            self.select(id, root, 0)
        } else {
            self.select(id, 0, root)
        })
    }

    pub(super) fn project(&mut self, root: Id, bits: u128) -> Id {
        let mut projected = vec![0, 1];
        for i in 2..=root {
            let (bit, l, h) = self.split(i);
            let (l, h) = (projected[l], projected[h]);
            projected.push(if bits & bit == 0 {
                self.select(l, 1, h)
            } else {
                self.node(bit, l, h)
            });
        }
        projected[root]
    }

    pub(super) fn fits(&self, root: Id, bits: u128, extent: usize) -> bool {
        if self.exhausted {
            return false;
        }
        let through = |bit: u128| bit | bit.saturating_sub(1);
        let mut counts = vec![0usize, 1];
        let extend = |n: usize, free: u128| {
            n.saturating_mul(1usize.checked_shl(free.count_ones()).unwrap_or(usize::MAX))
        };
        for id in 2..=root {
            let (bit, l, h) = self.split(id);
            let child = |k| extend(counts[k], bits & (bit - 1) & !through(self.split(k).0));
            counts.push(child(l).saturating_add(child(h)));
        }
        extend(counts[root], bits & !through(self.split(root).0)) <= extent
    }

    pub(super) fn visit(
        &self,
        root: Id,
        free: u128,
        value: u128,
        f: &mut dyn FnMut(u128) -> Option<()>,
    ) -> Option<()> {
        match root {
            0 => Some(()),
            1 => {
                let mut sub = free;
                loop {
                    f(value | sub)?;
                    if sub == 0 {
                        return Some(());
                    }
                    sub = (sub - 1) & free;
                }
            }
            _ => {
                let (bit, l, h) = self.split(root);
                self.visit(h, free & !bit, value | bit, f)?;
                self.visit(l, free & !bit, value, f)
            }
        }
    }
}
