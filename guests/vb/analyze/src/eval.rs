//! One lifted block run on abstract values: registers and the bytes this
//! path stored.

use std::collections::BTreeMap;
use std::rc::Rc;

use relift_cpu_v810::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Flow, Next, Op, Reg, Width};

use crate::image::{Image, ROOT_STACK};
use crate::val::Abs;

/// The most addresses a load or store is followed at.
const ADDRS_MAX: usize = 64;
/// The most bytes a path keeps.
const PATH_BYTES: usize = 4096;

/// What a flag-setting block left for a branch to split on: for each value
/// of one register it read (a small set), the flags Z, S, OV and CY that
/// value gave.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Partition {
    /// The register.
    pub reg: Reg,
    /// Each value with its flags (bit 0 Z, 1 S, 2 OV, 3 CY).
    pub rows: Rc<[(u64, u8)]>,
}

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Abs>,
    /// The bytes this path stored at known addresses.
    pub mem: Rc<BTreeMap<u32, Abs>>,
    /// The return addresses of the calls this path made that have not
    /// returned.
    pub frames: Vec<u32>,
    /// The last compare with a constant, while its register and the flags
    /// hold.
    pub cmp: Option<Partition>,
}

impl State {
    /// Every register unknown but r0 and, when given, the stack pointer.
    #[must_use]
    pub fn unknown(sp: Option<u32>) -> State {
        let mut regs = vec![Abs::T; regs::DECLS.len()];
        regs[0] = Abs::K(0);
        if let Some(sp) = sp {
            regs[regs::SP.index()] = Abs::K(u64::from(sp));
        }
        State {
            regs,
            mem: Rc::new(BTreeMap::new()),
            frames: Vec::new(),
            cmp: None,
        }
    }

    /// The least state holding both.
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let regs = self
            .regs
            .iter()
            .zip(&o.regs)
            .map(|(a, b)| a.join(b))
            .collect();
        let mem = self
            .mem
            .iter()
            .filter_map(|(a, v)| o.mem.get(a).map(|w| (*a, v.join(w))))
            .collect();
        State {
            regs,
            mem: Rc::new(mem),
            frames: self.frames.clone(),
            cmp: if self.cmp == o.cmp {
                self.cmp.clone()
            } else {
                None
            },
        }
    }

    /// The join, with every value that differs made unknown, so that a
    /// loop's states stop growing.
    #[must_use]
    pub fn widen(&self, o: &State) -> State {
        let mut j = self.join(o);
        for (i, r) in j.regs.iter_mut().enumerate() {
            if self.regs[i] != o.regs[i] {
                *r = Abs::T;
            }
        }
        let mem = Rc::make_mut(&mut j.mem);
        mem.retain(|a, _| self.mem.get(a) == o.mem.get(a));
        j
    }
}

/// How a block ended.
#[derive(Clone, Debug)]
pub enum Exit {
    /// At these addresses (a known constant, both sides of an unknown
    /// condition, or every value of a computed address).
    To(Vec<u64>),
    /// At a computed address nothing is known about.
    Unknown,
}

/// A block's effects.
#[derive(Clone, Debug)]
pub struct Done {
    /// The state at the exit.
    pub state: State,
    /// Where it goes.
    pub exit: Exit,
    /// The kind of transfer.
    pub flow: Flow,
    /// The condition of a conditional exit was unknown.
    pub split: bool,
}

fn mask(w: Width) -> u64 {
    if w.bits() >= 64 {
        u64::MAX
    } else {
        (1u64 << w.bits()) - 1
    }
}

fn width_of(b: &Block, v: relift_ir::Value) -> Width {
    b.width_of(v).unwrap_or(Width::W1)
}

fn sext(x: u64, from: Width, to: u64) -> u64 {
    let bits = from.bits();
    if bits == 0 || bits >= 64 {
        return x & to;
    }
    let sign = 1u64 << (bits - 1);
    let x = x & mask(from);
    (if x & sign != 0 { x | !mask(from) } else { x }) & to
}

fn read(img: &Image<'_>, mem: &BTreeMap<u32, Abs>, addr: &Abs, n: u32) -> Abs {
    let Some(addrs) = addr.elems().filter(|a| a.len() <= ADDRS_MAX) else {
        return Abs::T;
    };
    let mut out: Option<Abs> = None;
    for a in addrs {
        let a = a as u32;
        let mut bytes = Vec::with_capacity(n as usize);
        for i in 0..n {
            let at = a.wrapping_add(i);
            let b = match mem.get(&at) {
                Some(v) if own(at) => v.clone(),
                _ => img.byte(at).map_or(Abs::T, |x| Abs::K(u64::from(x))),
            };
            bytes.push(b);
        }
        let v = bytes.iter().rev().try_fold(Abs::K(0), |acc, b| {
            b.elems()?;
            Some(acc.map2(b, |hi, lo| (hi << 8) | (lo & 0xFF)))
        });
        let v = v.unwrap_or(Abs::T);
        out = Some(match out {
            None => v,
            Some(o) => o.join(&v),
        });
        if matches!(out, Some(Abs::T)) {
            break;
        }
    }
    out.unwrap_or(Abs::T)
}

/// Whether the bytes at `a` are the path's own: the handler roots' stack,
/// which nothing else writes. Work RAM may change under the path (an
/// interrupt handler's stores), so a path never trusts what it stored there.
fn own(a: u32) -> bool {
    (ROOT_STACK & !0xFFFF..(ROOT_STACK | 0xFFFF)).contains(&a)
}

fn keep(m: &mut BTreeMap<u32, Abs>, a: u32, v: Abs) {
    if m.len() < PATH_BYTES || m.contains_key(&a) {
        m.insert(a, v);
    }
}

/// An AND of anything with a constant of at most eight set bits: every
/// value made of those bits.
fn masks(a: &Abs, c: &Abs) -> Option<Abs> {
    let (k, other) = match (a.k(), c.k()) {
        (_, Some(k)) => (k, a),
        (Some(k), None) => (k, c),
        _ => return None,
    };
    if other.elems().is_some() || k.count_ones() > 8 {
        return None;
    }
    let bits: Vec<u64> = (0..64)
        .filter(|i| k >> i & 1 != 0)
        .map(|i| 1u64 << i)
        .collect();
    Some(Abs::of((0..1u64 << bits.len()).map(|n| {
        bits.iter()
            .enumerate()
            .filter(|(i, _)| n >> i & 1 != 0)
            .fold(0, |acc, (_, b)| acc | b)
    })))
}

/// Runs `b` on `st`.
#[must_use]
pub fn run(img: &Image<'_>, b: &Block, st: &State) -> Done {
    run_with(img, b, st, true)
}

fn flags_of(st: &State) -> Option<u8> {
    let bit = |r: Reg, n: u8| st.regs[r.index()].k().map(|v| ((v & 1) as u8) << n);
    Some(bit(regs::Z, 0)? | bit(regs::S, 1)? | bit(regs::OV, 2)? | bit(regs::CY, 3)?)
}

/// For a block that set the flags to more than one value: the register it
/// read whose values (a set of at most [`crate::val::SET_MAX`]) decide them,
/// with the flags of each value, found by running the block on each.
fn partition(img: &Image<'_>, b: &Block, st: &State, out: &State) -> Option<Partition> {
    if flags_of(out).is_some() {
        return None;
    }
    let written: Vec<Reg> = b
        .insts
        .iter()
        .filter_map(|i| match i.op {
            Op::Set(r, _) => Some(r),
            _ => None,
        })
        .collect();
    let read = b.insts.iter().filter_map(|i| match i.op {
        Op::Get(r) if r.index() < 32 && r.index() != 0 && !written.contains(&r) => Some(r),
        _ => None,
    });
    for r in read {
        let Some(vals) = st.regs[r.index()].elems().filter(|v| v.len() > 1) else {
            continue;
        };
        let mut rows = Vec::with_capacity(vals.len());
        for x in vals {
            let mut one = st.clone();
            one.regs[r.index()] = Abs::K(x);
            rows.push((x, flags_of(&run_with(img, b, &one, false).state)?));
        }
        return Some(Partition {
            reg: r,
            rows: rows.into(),
        });
    }
    None
}

fn run_with(img: &Image<'_>, b: &Block, st: &State, split: bool) -> Done {
    let mut vals: Vec<Abs> = Vec::with_capacity(b.insts.len());
    let mut writes: Vec<(usize, Abs)> = Vec::new();
    let mut mem = st.mem.clone();
    for inst in &b.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let m = mask(width);
        let v = |x: relift_ir::Value| vals[x.index()].clone();
        let wide = width.bits() > 64
            && !matches!(
                inst.op,
                Op::Const(_) | Op::Extract(..) | Op::Ext(ExtKind::Zero, _)
            );
        let r = if wide {
            Abs::T
        } else {
            match &inst.op {
                Op::Const(c) => {
                    let k = c.get();
                    if k > u128::from(u64::MAX) {
                        Abs::T
                    } else {
                        Abs::K(k as u64 & m)
                    }
                }
                Op::Get(reg) => st.regs[reg.index()].masked(m),
                Op::Set(reg, x) => {
                    writes.push((reg.index(), v(*x)));
                    Abs::K(0)
                }
                Op::Un(op, a) => v(*a).map(|x| eval_un(*op, u128::from(x), width) as u64 & m),
                Op::Bin(BinOp::And, a, c) if masks(&v(*a), &v(*c)).is_some() => {
                    masks(&v(*a), &v(*c)).unwrap_or(Abs::T)
                }
                Op::Bin(op, a, c) => v(*a).map2(&v(*c), |x, y| {
                    eval_bin(*op, u128::from(x), u128::from(y), width) as u64 & m
                }),
                Op::Cmp(op, a, c) => {
                    let aw = width_of(b, *a);
                    v(*a).map2(&v(*c), |x, y| {
                        u64::from(eval_cmp(*op, u128::from(x), u128::from(y), aw))
                    })
                }
                Op::Select(c, a, e) => match v(*c) {
                    Abs::K(0) => v(*e),
                    Abs::K(_) => v(*a),
                    _ => v(*a).join(&v(*e)),
                },
                Op::Ext(kind, a) => {
                    let aw = width_of(b, *a);
                    match kind {
                        ExtKind::Zero => v(*a).masked(mask(aw)),
                        ExtKind::Sign => v(*a).map(|x| sext(x, aw, m)),
                    }
                }
                Op::Extract(a, lo) => v(*a).map(|x| (x >> lo) & m),
                Op::Concat(h, l) => {
                    let lw = width_of(b, *l);
                    v(*h).map2(&v(*l), |x, y| ((x << lw.bits()) | (y & mask(lw))) & m)
                }
                Op::Load { addr, .. } | Op::IoLoad { addr, .. } => {
                    read(img, &mem, &v(*addr), width.bits() / 8)
                }
                Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                    let n = width_of(b, *value).bits() / 8;
                    let val = v(*value);
                    if let Some(addrs) = v(*addr).elems().filter(|a| a.len() <= ADDRS_MAX) {
                        let strong = addrs.len() == 1;
                        let mm = Rc::make_mut(&mut mem);
                        for a in addrs {
                            for i in 0..n {
                                let at = (a as u32).wrapping_add(i);
                                let byte = val.map(|x| (x >> (8 * i)) & 0xFF);
                                let byte = if strong {
                                    byte
                                } else {
                                    mm.get(&at).map_or(Abs::T, |p| p.join(&byte))
                                };
                                keep(mm, at, byte);
                            }
                        }
                    }
                    Abs::K(0)
                }
                Op::Tick(_)
                | Op::TickIf(..)
                | Op::Sync
                | Op::Fence(_)
                | Op::ClearExclusive
                | Op::Guard(..) => Abs::K(0),
                _ => Abs::T,
            }
        };
        let r = match (&r, &inst.op) {
            (Abs::T, op) if width.bits() <= 8 && !matches!(op, Op::Set(..)) => {
                Abs::of(0..(1u64 << width.bits()))
            }
            _ => r,
        };
        vals.push(r);
    }
    let mut state = st.clone();
    let mut flags = false;
    for (i, x) in writes {
        if (regs::Z.index()..=regs::CY.index()).contains(&i) {
            flags = true;
        }
        state.regs[i] = x.masked(mask(regs::DECLS[i].width));
        if st.cmp.as_ref().is_some_and(|c| c.reg.index() == i) {
            state.cmp = None;
        }
    }
    state.regs[0] = Abs::K(0);
    state.mem = mem;
    if flags {
        state.cmp = if split {
            partition(img, b, st, &state)
        } else {
            None
        };
    }
    let (exit, split) = match b.exit.next {
        Next::Const(t) => (Exit::To(vec![t]), false),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match vals[cond.index()] {
            Abs::K(0) => (Exit::To(vec![not_taken]), false),
            Abs::K(_) => (Exit::To(vec![taken]), false),
            _ => (Exit::To(vec![taken, not_taken]), true),
        },
        Next::Dynamic(x) => match vals[x.index()].elems() {
            Some(e) => (Exit::To(e), false),
            None => (Exit::Unknown, false),
        },
    };
    Done {
        state,
        exit,
        flow: b.exit.flow,
        split,
    }
}

/// Whether the V810's branch condition `cond` holds for flags `f` (bit 0
/// Z, 1 S, 2 OV, 3 CY).
#[must_use]
pub fn cond_holds(cond: u32, f: u8) -> bool {
    let (z, sg, ov, cy) = (f & 1 != 0, f & 2 != 0, f & 4 != 0, f & 8 != 0);
    let lt = sg != ov;
    let t = match cond & 7 {
        0 => ov,
        1 => cy,
        2 => z,
        3 => z || cy,
        4 => sg,
        5 => true,
        6 => lt,
        _ => z || lt,
    };
    t != (cond & 8 != 0)
}

/// The partitioned register restricted to the values for which a branch of
/// condition `cond` goes `taken` or not, when that changes it.
#[must_use]
pub fn bound(st: &State, p: &Partition, cond: u32, taken: bool) -> Option<Abs> {
    let kept: Vec<u64> = p
        .rows
        .iter()
        .filter(|(_, f)| cond_holds(cond, *f) == taken)
        .map(|(x, _)| *x)
        .collect();
    if kept.is_empty() {
        return None;
    }
    let v = Abs::of(kept);
    (v != st.regs[p.reg.index()]).then_some(v)
}
