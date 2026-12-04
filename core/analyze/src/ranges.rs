//! Upper bounds of register values: a forward propagation over a function's
//! control flow that gives, for a register at an instruction, the largest
//! value it can hold (unsigned), where the instructions before it prove one.
//!
//! The bounds come from the widths and masks of what wrote the register: a
//! constant, an `and` with a bounded operand, a right shift, a one-bit
//! comparison result, a zero extension or extract, and sums, products and
//! left shifts of bounded values that cannot wrap. Anything else holds the
//! largest value of its width, which is not recorded. A jump table whose
//! code has no bound check takes its entry count from this.

use std::collections::{BTreeMap, HashMap};

use relift_ir::{BinOp, Block, ExtKind, Flow, Next, Op, Reg, Value};

use crate::Insn;

/// A register written this many times with a growing bound is given up on
/// (a loop that keeps adding to it).
const WIDEN: u32 = 4;

fn const_of(b: &Block, v: Value) -> Option<u128> {
    match b.insts.get(v.index())?.op {
        Op::Const(c) => Some(c.get()),
        _ => None,
    }
}

fn spread(max: u128) -> u128 {
    if max == 0 {
        0
    } else {
        u128::MAX >> max.leading_zeros()
    }
}

/// The largest value instruction `i` of `b` can produce, given the bounds
/// of the values before it and of the registers.
fn bound(b: &Block, vals: &[u128], known: &HashMap<Reg, u128>, i: usize) -> Option<u128> {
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
                BinOp::Shl => match const_of(b, *y).and_then(|c| u32::try_from(c).ok()) {
                    Some(c) if c < 128 && mx.leading_zeros() >= c => mx << c,
                    _ => full,
                },
                BinOp::LShr => match const_of(b, *y).and_then(|c| u32::try_from(c).ok()) {
                    Some(c) => mx.checked_shr(c).unwrap_or(0),
                    None => mx,
                },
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
        Op::Extract(x, lo) => get(*x).checked_shr(u32::from(*lo)).unwrap_or(0),
        Op::Select(_, x, y) => get(*x).max(get(*y)),
        _ => full,
    };
    Some(r.min(full))
}

/// Joins `from` into `into` (the larger bound, and nothing for a register
/// one of them does not bound); whether `into` changed, and the registers
/// whose bound grew.
fn join(into: &mut HashMap<Reg, u128>, from: &HashMap<Reg, u128>) -> (bool, Vec<Reg>) {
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
/// trap keeps only the `preserved` registers; a computed jump continues at
/// the targets `tables` holds for it.
pub(crate) fn in_states(
    insts: &BTreeMap<u64, Insn>,
    tables: &BTreeMap<u64, Vec<u64>>,
    entry: u64,
    preserved: &[Reg],
) -> HashMap<u64, HashMap<Reg, u128>> {
    let mut ins: HashMap<u64, HashMap<Reg, u128>> = HashMap::new();
    let mut visits: HashMap<u64, u32> = HashMap::new();
    ins.insert(entry, HashMap::new());
    let mut work = vec![entry];
    let mut steps = 0usize;
    let mut vals: Vec<u128> = Vec::new();
    while let Some(pc) = work.pop() {
        steps += 1;
        if steps > 200_000 {
            break;
        }
        let Some(Insn::Lifted(b)) = insts.get(&pc) else {
            continue;
        };
        let known = ins.get(&pc).cloned().unwrap_or_default();
        vals.clear();
        for n in 0..b.insts.len() {
            let v = bound(b, &vals, &known, n).unwrap_or(u128::MAX);
            vals.push(v);
        }
        let mut out = known;
        for inst in &b.insts {
            if let Op::Set(r, x) = &inst.op {
                let full = b.regs.width(*r).mask();
                match vals[x.index()] {
                    m if m < full => {
                        out.insert(*r, m);
                    }
                    _ => {
                        out.remove(r);
                    }
                }
            }
        }
        if matches!(b.exit.flow, Flow::Call { .. } | Flow::Trap(_)) {
            out.retain(|r, _| preserved.contains(r));
        }
        let mut succ = Vec::new();
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => {}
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
            (_, Next::Dynamic(_)) => succ.extend(tables.get(&pc).into_iter().flatten()),
        }
        for s in succ {
            if !insts.contains_key(&s) {
                continue;
            }
            match ins.get_mut(&s) {
                None => {
                    ins.insert(s, out.clone());
                    work.push(s);
                }
                Some(e) => {
                    let (changed, grew) = join(e, &out);
                    if !grew.is_empty() {
                        let n = visits.entry(s).or_default();
                        *n += 1;
                        if *n >= WIDEN {
                            e.retain(|r, _| !grew.contains(r));
                        }
                    }
                    if changed {
                        work.push(s);
                    }
                }
            }
        }
    }
    ins
}
