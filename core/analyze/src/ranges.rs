//! Upper bounds of register values: a forward propagation over a function's
//! control flow that gives, for a register at an instruction, the largest
//! value it can hold (unsigned), where the instructions before it prove one.
//!
//! The bounds come from the widths and masks of what wrote the register: a
//! constant, an `and` with a bounded operand, a right shift, a one-bit
//! comparison result, a zero extension or extract, and sums, products and
//! left shifts of bounded values that cannot wrap. Anything else holds the
//! largest value of its width, which is not recorded. A register whose low
//! part was written on its own (x86's `shr al, 6`, a concatenation of the
//! old high bits and the new low byte) also keeps that part's bound, which a
//! later read of those low bits (`movzx eax, al`) gets. A jump table whose
//! code has no bound check takes its entry count from this.
//!
//! Branches narrow it: a one-bit register set to whether the low bits of a
//! register equal a constant (x86's `cmp eax, 9` setting ZF), followed by a
//! branch on that bit alone, gives the register (and every register that
//! holds a copy of those low bits, `mov edi, eax` before the compare) that
//! constant on the edge where the bit is 1.

use std::collections::{BTreeMap, BTreeSet, HashMap};

use relift_ir::interp::{self, Fault, GuestMemory, NoDevices, NoIntrinsics, State};
use relift_ir::{BinOp, Block, CmpOp, ExtKind, Flow, Next, Op, Reg, Value};

use crate::Insn;

/// A register written this many times with a growing bound is given up on
/// (a loop that keeps adding to it).
const WIDEN: u32 = 4;

pub(super) fn const_of(b: &Block, v: Value) -> Option<u128> {
    match b.insts.get(v.index())?.op {
        Op::Const(c) => Some(c.get()),
        _ => None,
    }
}

fn shift_count(b: &Block, mut v: Value) -> Option<u32> {
    let mut shift = 0u32;
    let mut mask = u128::MAX;
    loop {
        let inst = b.insts.get(v.index())?;
        mask &= inst.width?.mask().checked_shr(shift).unwrap_or(0);
        match inst.op {
            Op::Const(c) => {
                return u32::try_from(c.get().checked_shr(shift).unwrap_or(0) & mask).ok();
            }
            Op::Extract(x, lo) => {
                v = x;
                shift = shift.saturating_add(u32::from(lo));
            }
            _ => return None,
        }
    }
}

fn spread(max: u128) -> u128 {
    if max == 0 {
        0
    } else {
        u128::MAX >> max.leading_zeros()
    }
}

/// Bounds known when an instruction starts: of whole registers, and of the
/// low bits of registers whose low part was written on its own (by bit
/// count, the largest value of those bits).
#[derive(Clone, Default)]
struct Bounds {
    max: HashMap<Reg, u128>,
    low: HashMap<Reg, (u32, u128)>,
    /// One-bit registers that hold whether the low `bits` of a register
    /// equal a constant: flag -> (register, bits, constant).
    eqs: HashMap<Reg, (Reg, u32, u128)>,
    /// Registers that hold the low `bits` of another, zero-extended:
    /// copy -> (register, bits).
    copies: HashMap<Reg, (Reg, u32)>,
}

/// The register and bit count whose low bits `v` is, zero-extended or not:
/// a read of the whole register, or an extract of its low bits.
pub(super) fn low_of(b: &Block, v: Value) -> Option<(Reg, u32)> {
    let w = b.width_of(v)?.bits();
    match &b.insts.get(v.index())?.op {
        Op::Get(r) => Some((*r, w)),
        Op::Extract(x, 0) => match &b.insts.get(x.index())?.op {
            Op::Get(r) => Some((*r, w)),
            _ => None,
        },
        Op::Ext(ExtKind::Zero, x) => low_of(b, *x),
        _ => None,
    }
}

/// `x` as (low bits of a register) minus a constant: the register's low
/// bits themselves (minus 0), or a subtraction of a constant from them.
fn minus_const(b: &Block, x: Value) -> Option<(Reg, u32, u128)> {
    if let Some((r, bits)) = low_of(b, x) {
        return Some((r, bits, 0));
    }
    let Op::Bin(BinOp::Sub, p, q) = &b.insts.get(x.index())?.op else {
        return None;
    };
    let k = const_of(b, *q)?;
    let (r, bits) = low_of(b, *p)?;
    (b.width_of(x).map(|w| w.bits()) == Some(bits)).then_some((r, bits, k))
}

/// Whether `v` is `(low bits of a register) == constant`: a compare of the
/// low bits with the constant, a compare of their difference with 0, or
/// the borrow out of `difference - 1` (1 exactly when the difference is 0:
/// how x86's ZF comes out of the Sail model, `zext(x - k) - 1` at bit 32).
pub(super) fn eq_of(b: &Block, v: Value) -> Option<(Reg, u32, u128)> {
    match &b.insts.get(v.index())?.op {
        Op::Cmp(CmpOp::Eq, x, y) => {
            for (a, c) in [(*x, *y), (*y, *x)] {
                let Some(k) = const_of(b, c) else {
                    continue;
                };
                if let Some((r, bits)) = low_of(b, a) {
                    return Some((r, bits, k));
                }
                if k == 0
                    && let Some(e) = minus_const(b, a)
                {
                    return Some(e);
                }
            }
            None
        }
        Op::Extract(s, top) => {
            let Op::Bin(BinOp::Sub, c, one) = &b.insts.get(s.index())?.op else {
                return None;
            };
            if const_of(b, *one) != Some(1) {
                return None;
            }
            let Op::Concat(hi, x) = &b.insts.get(c.index())?.op else {
                return None;
            };
            let w = b.width_of(*x)?.bits();
            if const_of(b, *hi) != Some(0) || u32::from(*top) != w {
                return None;
            }
            minus_const(b, *x)
        }
        _ => None,
    }
}

/// Memory that faults on every access: a branch decided by a register alone
/// reads none.
struct NoMemory;

impl GuestMemory for NoMemory {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: u32::try_from(buf.len()).unwrap_or(u32::MAX),
            write: false,
        })
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: u32::try_from(data.len()).unwrap_or(u32::MAX),
            write: true,
        })
    }
}

/// The most other one-bit registers [`where_set`] tries every value of.
const OTHER_BITS: usize = 8;

/// For a block that ends in a conditional branch, where it goes when the
/// one-bit register `flag` is 1, when the branch is decided by `flag` alone:
/// run for every value of the other registers it reads (one-bit registers
/// only, at most [`OTHER_BITS`]; x86's `jne` reads every flag and picks
/// ZF's bit), the target follows `flag` and nothing else.
fn where_set(b: &Block, flag: Reg) -> Option<u64> {
    flag_target(b, flag, None)
}

/// As `where_set`, with an optional second bit held clear.
pub(super) fn flag_target(b: &Block, flag: Reg, clear: Option<Reg>) -> Option<u64> {
    if !matches!(b.exit.next, Next::Select { .. }) {
        return None;
    }
    let mut others = Vec::new();
    for i in &b.insts {
        match &i.op {
            Op::Get(r) if *r == flag || Some(*r) == clear => {}
            Op::Get(r) if b.regs.width(*r).bits() == 1 => {
                if !others.contains(r) {
                    others.push(*r);
                }
            }
            Op::Get(_) | Op::Load { .. } | Op::Intrinsic { .. } => return None,
            _ => {}
        }
    }
    if others.len() > OTHER_BITS {
        return None;
    }
    let mut to = [None::<u64>; 2];
    for z in 0..2u128 {
        for combo in 0..1u32 << others.len() {
            let mut st = State::new(b.regs.len());
            st.regs[flag.index()] = z;
            for (n, r) in others.iter().enumerate() {
                st.regs[r.index()] = u128::from((combo >> n) & 1);
            }
            let next =
                interp::run_verified(b, &mut st, &mut NoMemory, &mut NoIntrinsics, &mut NoDevices)
                    .ok()?
                    .next;
            match to[z as usize] {
                None => to[z as usize] = Some(next),
                Some(t) if t == next => {}
                Some(_) => return None,
            }
        }
    }
    let (t0, t1) = (to[0]?, to[1]?);
    (t0 != t1).then_some(t1)
}

/// The low part of a value with a bound of its own: for a concatenation,
/// its low operand's width and bound; for a register read, what `low` holds.
fn low_part(
    b: &Block,
    vals: &[u128],
    lows: &[Option<(u32, u128)>],
    low: &HashMap<Reg, (u32, u128)>,
    i: usize,
) -> Option<(u32, u128)> {
    match &b.insts[i].op {
        Op::Concat(_, l) => {
            let bits = b.width_of(*l)?.bits();
            Some((bits, vals.get(l.index()).copied()?))
        }
        Op::Get(r) => low.get(r).copied(),
        Op::Ext(ExtKind::Zero, x) => lows.get(x.index()).copied().flatten(),
        _ => None,
    }
}

/// The largest value instruction `i` of `b` can produce, given the bounds
/// of the values before it (and of their low parts) and of the registers.
fn bound(
    exact: &mut dyn FnMut(Value) -> Option<u128>,
    b: &Block,
    vals: &[u128],
    lows: &[Option<(u32, u128)>],
    known: &HashMap<Reg, u128>,
    i: usize,
) -> Option<u128> {
    let inst = &b.insts[i];
    let w = inst.width?;
    let full = w.mask();
    let get = |v: Value| vals.get(v.index()).copied().unwrap_or(u128::MAX);
    let r = match &inst.op {
        Op::Const(c) => c.get(),
        Op::Get(r) => known.get(r).copied().unwrap_or(full),
        Op::Bin(op, x, y) => {
            let (mx, my) = (get(*x), get(*y));
            match op {
                BinOp::Add => mx.checked_add(my).unwrap_or(full),
                BinOp::Mul => mx.checked_mul(my).unwrap_or(full),
                BinOp::And => mx.min(my),
                BinOp::Or | BinOp::Xor => spread(mx.max(my)),
                BinOp::Shl => match shift_count(b, *y) {
                    Some(c) if c < 128 && mx.leading_zeros() >= c => mx << c,
                    _ => full,
                },
                BinOp::LShr => {
                    match shift_count(b, *y).or_else(|| u32::try_from(exact(*y)?).ok()) {
                        Some(c) => mx.checked_shr(c).unwrap_or(0),
                        None => mx,
                    }
                }
                BinOp::UDiv => match const_of(b, *y) {
                    Some(c) if c > 0 => mx / c,
                    _ => mx,
                },
                BinOp::URem => match const_of(b, *y) {
                    Some(c) if c > 0 => (c - 1).min(mx),
                    _ => mx,
                },
                _ => full,
            }
        }
        Op::Ext(ExtKind::Zero, x) => get(*x),
        Op::Ext(ExtKind::Sign, x) => {
            let from = b.width_of(*x).map_or(128, |x| x.bits());
            if from < 128 && get(*x) < 1u128 << (from - 1) {
                get(*x)
            } else {
                full
            }
        }
        Op::Extract(x, 0) => match lows.get(x.index()).copied().flatten() {
            Some((bits, max)) if w.bits() <= bits => max.min(get(*x)),
            _ => get(*x),
        },
        Op::Extract(x, lo) => get(*x).checked_shr(u32::from(*lo)).unwrap_or(0),
        Op::Select(c, x, y)
            if [x, y]
                .iter()
                .any(|v| matches!(b.insts[v.index()].op, Op::Bin(BinOp::LShr, ..))) =>
        {
            match exact(*c) {
                Some(0) => get(*y),
                Some(_) => get(*x),
                None => get(*x).max(get(*y)),
            }
        }
        Op::Select(_, x, y) => get(*x).max(get(*y)),
        _ => full,
    };
    Some(r.min(full))
}

/// Joins `from` into `into` (the larger bound, and nothing for a register
/// one of them does not bound); whether `into` changed, and the registers
/// whose bound grew.
fn join(into: &mut Bounds, from: &Bounds) -> (bool, Vec<Reg>) {
    let (mut changed, mut grew) = join_max(&mut into.max, &from.max);
    let (e, c) = (into.eqs.len(), into.copies.len());
    into.eqs.retain(|f, v| from.eqs.get(f) == Some(v));
    into.copies.retain(|r, v| from.copies.get(r) == Some(v));
    changed |= into.eqs.len() != e || into.copies.len() != c;
    into.low.retain(|r, (bits, m)| match from.low.get(r) {
        Some(&(b, o)) if b == *bits => {
            if o > *m {
                *m = o;
                changed = true;
                grew.push(*r);
            }
            true
        }
        _ => {
            changed = true;
            false
        }
    });
    grew.dedup();
    (changed, grew)
}

fn join_max(into: &mut HashMap<Reg, u128>, from: &HashMap<Reg, u128>) -> (bool, Vec<Reg>) {
    let mut changed = false;
    let mut grew = Vec::new();
    into.retain(|r, m| match from.get(r) {
        None => {
            changed = true;
            false
        }
        Some(&o) => {
            if o > *m {
                *m = o;
                changed = true;
                grew.push(*r);
            }
            true
        }
    });
    (changed, grew)
}

/// The registers with a proven upper bound when each instruction of the
/// function at `entry` starts. Nothing is bounded at the entry; a call or
/// trap keeps only the `preserved` registers (a call whose return point is
/// in `dead` carries nothing there); a computed jump continues at
/// the targets `tables` holds for it. A direct call to code `kept_by` can
/// read keeps only what its callee's code proves it gives back
/// ([`crate::keeps`]).
pub(crate) fn in_states(
    insts: &BTreeMap<u64, Insn>,
    tables: &BTreeMap<u64, Vec<u64>>,
    entry: u64,
    preserved: &[Reg],
    dead: &BTreeSet<u64>,
    kept_by: &dyn Fn(u64) -> Option<Vec<Reg>>,
    constants: &HashMap<u64, HashMap<Reg, u128>>,
) -> HashMap<u64, HashMap<Reg, u128>> {
    let mut ins: HashMap<u64, Bounds> = HashMap::new();
    let mut visits: HashMap<u64, u32> = HashMap::new();
    ins.insert(entry, Bounds::default());
    let mut work = vec![entry];
    let mut steps = 0usize;
    let mut folded = Vec::<Option<u128>>::new();
    let mut vals: Vec<u128> = Vec::new();
    let mut lows: Vec<Option<(u32, u128)>> = Vec::new();
    while let Some(pc) = work.pop() {
        steps += 1;
        if steps > 200_000 {
            break;
        }
        let Some(Insn::Lifted(b)) = insts.get(&pc) else {
            continue;
        };
        let known = ins.get(&pc).cloned().unwrap_or_default();
        folded.clear();
        let mut exact =
            |value: Value| crate::consts::fold_to(b, constants.get(&pc)?, &mut folded, value);
        vals.clear();
        lows.clear();
        for n in 0..b.insts.len() {
            let v = bound(&mut exact, b, &vals, &lows, &known.max, n).unwrap_or(u128::MAX);
            vals.push(v);
            lows.push(low_part(b, &vals, &lows, &known.low, n));
        }
        let mut out = known;
        for inst in &b.insts {
            if let Op::Set(r, x) = &inst.op {
                out.eqs.retain(|f, (s, _, _)| f != r && s != r);
                out.copies.retain(|c, (s, _)| c != r && s != r);
                if let Some(e) = eq_of(b, *x).filter(|e| e.0 != *r) {
                    out.eqs.insert(*r, e);
                }
                if let Some((s, bits)) = low_of(b, *x).filter(|(s, _)| s != r)
                    && bits <= b.regs.width(*r).bits()
                {
                    out.copies.insert(*r, (s, bits));
                }
                let full = b.regs.width(*r).mask();
                match vals[x.index()] {
                    m if m < full => {
                        out.max.insert(*r, m);
                    }
                    _ => {
                        out.max.remove(r);
                    }
                }
                match lows[x.index()] {
                    Some((bits, m)) if m < (1u128 << bits) - 1 => {
                        out.low.insert(*r, (bits, m));
                    }
                    _ => {
                        out.low.remove(r);
                    }
                }
            }
        }
        if matches!(b.exit.flow, Flow::Call { .. } | Flow::Trap(_)) {
            out.max.retain(|r, _| preserved.contains(r));
            out.low.retain(|r, _| preserved.contains(r));
            out.eqs
                .retain(|f, (s, _, _)| preserved.contains(f) && preserved.contains(s));
            out.copies
                .retain(|c, (s, _)| preserved.contains(c) && preserved.contains(s));
        }
        if let (Flow::Call { .. }, Next::Const(t)) = (b.exit.flow, b.exit.next)
            && let Some(kept) = kept_by(t)
        {
            out.max.retain(|r, _| kept.contains(r));
            out.low.retain(|r, _| kept.contains(r));
            out.eqs
                .retain(|f, (s, _, _)| kept.contains(f) && kept.contains(s));
            out.copies
                .retain(|c, (s, _)| kept.contains(c) && kept.contains(s));
        }
        // The edge on which a flag of `eqs` is 1 knows the constant.
        let mut narrowed: Option<(u64, Bounds)> = None;
        if matches!(b.exit.next, Next::Select { .. }) {
            for (&f, &(s, bits, k)) in &out.eqs {
                let Some(to) = where_set(b, f) else {
                    continue;
                };
                let mut n = narrowed
                    .take()
                    .filter(|(t, _)| *t == to)
                    .map_or_else(|| out.clone(), |(_, n)| n);
                let set = |r: Reg, n: &mut Bounds| {
                    if bits >= b.regs.width(r).bits() {
                        n.max.insert(r, k);
                    } else {
                        n.low.insert(r, (bits, k));
                    }
                };
                set(s, &mut n);
                for (&c, &(src, cb)) in &out.copies {
                    if src == s && cb == bits {
                        n.max.insert(c, k);
                    }
                }
                narrowed = Some((to, n));
                break;
            }
        }
        let mut succ = Vec::new();
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => succ.extend(b.select_targets()),
            (Flow::Call { ret }, _) if dead.contains(&ret) => {}
            (Flow::Call { ret }, _) => succ.push(ret),
            (_, Next::Const(t)) => succ.push(t),
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                succ.push(taken);
                succ.push(not_taken);
            }
            (_, Next::Dynamic(_)) => {
                succ.extend(tables.get(&pc).into_iter().flatten());
                succ.extend(b.select_targets());
            }
        }
        for s in succ {
            if !insts.contains_key(&s) {
                continue;
            }
            let edge = match &narrowed {
                Some((to, n)) if *to == s => n,
                _ => &out,
            };
            match ins.get_mut(&s) {
                None => {
                    ins.insert(s, edge.clone());
                    work.push(s);
                }
                Some(e) => {
                    let (changed, grew) = join(e, edge);
                    if !grew.is_empty() {
                        let n = visits.entry(s).or_default();
                        *n += 1;
                        if *n >= WIDEN {
                            e.max.retain(|r, _| !grew.contains(r));
                            e.low.retain(|r, _| !grew.contains(r));
                        }
                    }
                    if changed {
                        work.push(s);
                    }
                }
            }
        }
    }
    ins.into_iter().map(|(pc, b)| (pc, b.max)).collect()
}
