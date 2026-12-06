//! The range cut. In a run of instructions that only fall through to one
//! another, the guards that check an address of one base register plus a
//! constant ([`Frontend::guard_addr`]) become one guard at the run's start
//! over the interval their addresses span ([`Frontend::range_guard`]).
//! When that guard fails, the function stores the context and leaves
//! through dispatch at the same instruction. That instruction is no entry
//! of the hot unit, so dispatch runs the cold copy there, which keeps
//! every guard: the fault lands at the exact instruction, with the
//! instructions before it run. The caller cuts only where a cold copy
//! exists (`Options::cold_unit`).

use std::collections::{BTreeMap, BTreeSet};

use relift_guest::Frontend;
use relift_ir::{BinOp, Block, Builder, Exit, Flow, Konst, Next, Op, Reg, Value, Width};

/// The guard code of a range guard. Its slow path is the emitter's own:
/// store the context and leave through dispatch at the guarded instruction.
pub(crate) const RANGE_EXIT: u32 = 0xFFFF_FE52;

/// The widest interval one range guard covers, in bytes.
const SPAN: u128 = 1 << 40;

/// A value known to be the entry value of `base` plus `off`, wrapping.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Sym {
    base: Reg,
    off: i64,
}

/// One address guard of a run: the instruction, the guard's index, code
/// and address.
struct Found {
    pc: u64,
    at: usize,
    code: u32,
    addr: Sym,
}

/// Whether the run may go on from block `b` to the next instruction: a
/// plain fall-through, with no sync point, device access or guard whose
/// slow path continues there.
fn falls_through(fe: &dyn Frontend, b: &Block, next: u64) -> bool {
    b.exit.next == Next::Const(next)
        && b.exit.flow == Flow::Jump
        && b.insts.iter().all(|i| match i.op {
            Op::Sync | Op::IoLoad { .. } | Op::IoStore { .. } => false,
            Op::Guard(_, code) => fe.guard_ends(code),
            _ => true,
        })
}

/// The address guards of block `b`, with `regs` the run's register values
/// at its entry; `regs` then holds them at its exit.
fn track(
    fe: &dyn Frontend,
    pc: u64,
    b: &Block,
    regs: &mut BTreeMap<Reg, Option<Sym>>,
    found: &mut Vec<Found>,
) {
    let n = b.insts.len();
    let mut sym: Vec<Option<Sym>> = vec![None; n];
    let mut konst: Vec<Option<u64>> = vec![None; n];
    let mut sets = Vec::new();
    for (i, inst) in b.insts.iter().enumerate() {
        let wide = inst.width.map(Width::bits) == Some(64);
        match inst.op {
            Op::Const(k) if wide => konst[i] = u64::try_from(k.get()).ok(),
            Op::Get(r) if wide => {
                sym[i] = regs
                    .get(&r)
                    .copied()
                    .unwrap_or(Some(Sym { base: r, off: 0 }));
            }
            Op::Set(r, v) => sets.push((r, sym[v.index()])),
            Op::Bin(BinOp::Add, x, y) if wide => {
                sym[i] = match (
                    sym[x.index()],
                    konst[x.index()],
                    sym[y.index()],
                    konst[y.index()],
                ) {
                    (Some(s), _, _, Some(k)) | (_, Some(k), Some(s), _) => Some(Sym {
                        base: s.base,
                        off: s.off.wrapping_add(k as i64),
                    }),
                    _ => None,
                };
            }
            Op::Bin(BinOp::Sub, x, y) if wide => {
                sym[i] = sym[x.index()].zip(konst[y.index()]).map(|(s, k)| Sym {
                    base: s.base,
                    off: s.off.wrapping_sub(k as i64),
                });
            }
            Op::Guard(_, code) => {
                if let Some(addr) = fe.guard_addr(b, i).and_then(|a| sym[a.index()]) {
                    found.push(Found {
                        pc,
                        at: i,
                        code,
                        addr,
                    });
                }
            }
            _ => {}
        }
    }
    for (r, s) in sets {
        regs.insert(r, s);
    }
}

/// `b` with the instructions of `pre` (a block whose values it may use)
/// first: every value of `b` moves up by `pre.insts.len()`.
fn prepend(pre: &Block, b: &Block) -> Block {
    let k = u32::try_from(pre.insts.len()).unwrap_or(u32::MAX);
    let up = |v: &Value| Value(v.0 + k);
    let mut out = b.clone();
    out.insts = pre.insts.clone();
    out.insts.extend(b.insts.iter().map(|i| relift_ir::Inst {
        op: i.op.map_values(&up),
        width: i.width,
    }));
    out.exit = Exit {
        next: match b.exit.next {
            Next::Select {
                cond,
                taken,
                not_taken,
            } => Next::Select {
                cond: up(&cond),
                taken,
                not_taken,
            },
            Next::Dynamic(v) => Next::Dynamic(up(&v)),
            n => n,
        },
        flow: b.exit.flow,
    };
    out
}

/// The range cut over the instructions `order` (the function's, in address
/// order) of `blocks`. `start(pc)` says the instruction may be reached
/// other than by falling through from the one before it; `hot(pc)` says it
/// is an entry of the hot unit (dispatch there would not reach the cold
/// copy). Gives the number of guards it removed.
pub(crate) fn cut(
    fe: &dyn Frontend,
    order: &[u64],
    blocks: &mut BTreeMap<u64, Block>,
    start: &dyn Fn(u64) -> bool,
    hot: &dyn Fn(u64) -> bool,
) -> usize {
    let mut runs: Vec<Vec<u64>> = Vec::new();
    let mut prev: Option<u64> = None;
    for &pc in order {
        let Some(b) = blocks.get(&pc) else {
            prev = None;
            continue;
        };
        let goes_on = prev
            .and_then(|p| blocks.get(&p))
            .is_some_and(|p| falls_through(fe, p, pc))
            && !start(pc);
        if goes_on {
            if let Some(r) = runs.last_mut() {
                r.push(pc);
            }
        } else {
            runs.push(vec![pc]);
        }
        prev = (b.pc == pc).then_some(pc);
    }
    let mut removed = 0;
    for mut run in runs {
        if run.first().is_some_and(|&pc| hot(pc)) {
            run.remove(0);
        }
        let Some(&first) = run.first() else { continue };
        let mut regs = BTreeMap::new();
        let mut found = Vec::new();
        for &pc in &run {
            track(fe, pc, &blocks[&pc], &mut regs, &mut found);
        }
        let mut groups: BTreeMap<(Reg, u32), Vec<&Found>> = BTreeMap::new();
        for f in &found {
            groups.entry((f.addr.base, f.code)).or_default().push(f);
        }
        let entry = &blocks[&first];
        let mut pre = Builder::new(entry.regs, entry.addr_width, entry.pc);
        let mut drop: BTreeMap<u64, BTreeSet<usize>> = BTreeMap::new();
        for ((base, code), fs) in &groups {
            let lo = fs.iter().map(|f| f.addr.off).min().unwrap_or(0);
            let hi = fs.iter().map(|f| f.addr.off).max().unwrap_or(0);
            if fs.len() < 2 || (i128::from(hi) - i128::from(lo)) as u128 >= SPAN {
                continue;
            }
            let w = Width::new(64);
            let b0 = pre.get(*base);
            let klo = pre.konst(w, u128::from(lo as u64));
            let khi = pre.konst(w, u128::from(hi as u64));
            let vlo = pre.add(b0, klo);
            let vhi = pre.add(b0, khi);
            let Some(bad) = fe.range_guard(*code, &mut pre, vlo, vhi) else {
                continue;
            };
            pre.guard(bad, RANGE_EXIT);
            for f in fs {
                drop.entry(f.pc).or_default().insert(f.at);
            }
            removed += fs.len();
        }
        if drop.is_empty() {
            continue;
        }
        for (pc, ats) in &drop {
            if let Some(b) = blocks.get_mut(pc) {
                for &at in ats {
                    b.insts[at] = relift_ir::Inst {
                        op: Op::Const(Konst::new(0)),
                        width: Some(Width::new(1)),
                    };
                }
                *b = relift_ir::dce(b);
            }
        }
        let pre = pre.finish(
            0,
            Exit {
                next: Next::Const(first),
                flow: Flow::Jump,
            },
        );
        if let Some(b) = blocks.get_mut(&first) {
            *b = prepend(&pre, b);
        }
    }
    removed
}
