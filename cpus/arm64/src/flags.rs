//! The FPSR census: whether a program can observe FPSR's cumulative flags.
//!
//! Producing the flags costs time, so a build produces them only for a
//! program that reads them: one with an `MRS Xt, FPSR` whose result can be
//! used. A read whose register is overwritten on every path before any use
//! (libgcc's soft-float `__sfp_handle_exceptions` raises exceptions this way)
//! does not count. A result left in `x0` at a return counts only when a
//! caller uses `x0` after the call, found by following call sites. A read
//! whose value only goes back into FPSR through logical operations (a
//! read-modify-write, [`rmw_write`]) does not count either, and its write
//! raises flags without ending a region.
//!
//! Register use is conservative: any IR `Get` of the register is a use, a
//! call uses `x0` to `x7` (and preserves `x19` to `x29`, so tracking goes on
//! after it), a computed jump uses everything, and a return uses `x0`.

use std::collections::{BTreeMap, BTreeSet};

use relift_ir::{Block, Flow, Next, Op};

use crate::regs;

pub mod fenv;
pub mod region;

/// One function as the census sees it: lifted blocks by address (`None` for
/// an instruction that did not lift) and the raw instruction words.
pub struct Function<'a> {
    /// The entry address.
    pub entry: u64,
    /// The instructions by address.
    pub insts: BTreeMap<u64, Option<&'a Block>>,
    /// The raw word at an address of the function.
    pub raw: &'a dyn Fn(u64) -> u32,
}

/// Whether `w` is `MRS Xt, FPSR`; gives `t`.
pub fn mrs_fpsr(w: u32) -> Option<u32> {
    (w & 0xffff_ffe0 == 0xd53b_4420).then_some(w & 31)
}

/// What a forward walk of one register found.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Use {
    /// Some path uses the value.
    Used,
    /// The value reaches a return in `x0` and is otherwise dead.
    Returned,
    /// Every path overwrites it first.
    Dead,
}

fn reads(b: &Block, r: relift_ir::Reg) -> bool {
    b.insts.iter().any(|i| matches!(i.op, Op::Get(g) if g == r))
}

fn writes(b: &Block, r: relift_ir::Reg) -> bool {
    b.insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(g, _) if g == r))
}

/// Follows register `t` from the instruction after `from` in `f`.
fn walk(f: &Function<'_>, t: u32, from: u64) -> Use {
    if t == 31 {
        return Use::Dead;
    }
    let r = regs::x(t);
    let mut seen = BTreeSet::new();
    let mut todo = vec![from];
    let mut out = Use::Dead;
    while let Some(pc) = todo.pop() {
        if !seen.insert(pc) {
            continue;
        }
        let Some(slot) = f.insts.get(&pc) else {
            // Off the function: a tail call or fall into another function.
            if t < 8 {
                return Use::Used;
            }
            continue;
        };
        let Some(b) = slot else {
            return Use::Used;
        };
        if reads(b, r) {
            return Use::Used;
        }
        if writes(b, r) {
            continue;
        }
        let next = |n: Next| -> Vec<u64> {
            match n {
                Next::Const(a) => vec![a],
                Next::Select {
                    taken, not_taken, ..
                } => vec![taken, not_taken],
                Next::Dynamic(_) => Vec::new(),
            }
        };
        match b.exit.flow {
            Flow::Return => {
                if t < 2 {
                    out = Use::Returned;
                }
            }
            Flow::Call { ret } => {
                if t < 19 {
                    if t < 8 {
                        return Use::Used;
                    }
                    continue;
                }
                todo.push(ret);
            }
            Flow::Trap(_) => {
                if t < 8 {
                    return Use::Used;
                }
                todo.extend(next(b.exit.next));
            }
            Flow::Jump => {
                if let Next::Dynamic(_) = b.exit.next {
                    // A jump table inside the function lands on known
                    // addresses, but stay conservative.
                    return Use::Used;
                }
                todo.extend(next(b.exit.next));
            }
        }
    }
    out
}

#[derive(Default)]
pub struct ReadCensus {
    pub live: BTreeSet<u64>,
    pub returned: BTreeMap<u64, BTreeSet<u64>>,
}

pub fn fpsr_read_census(fns: &[Function<'_>]) -> ReadCensus {
    let mut callers: BTreeMap<u64, Vec<(usize, u64)>> = BTreeMap::new();
    for (i, f) in fns.iter().enumerate() {
        for b in f.insts.values().flatten() {
            if let (Flow::Call { ret }, Next::Const(t)) = (b.exit.flow, b.exit.next) {
                callers.entry(t).or_default().push((i, ret));
            }
        }
    }
    let mut census = ReadCensus::default();
    for f in fns {
        for (&pc, b) in &f.insts {
            if b.is_none() || census.live.contains(&pc) {
                continue;
            }
            let Some(t) = mrs_fpsr((f.raw)(pc)) else {
                continue;
            };
            if rmw_write(f, pc).is_some() {
                continue;
            }
            match walk(f, t, pc + 4) {
                Use::Used => {
                    census.live.insert(pc);
                }
                Use::Dead => {}
                Use::Returned => match return_entries(fns, &callers, f.entry, t) {
                    None => {
                        census.live.insert(pc);
                    }
                    Some(entries) => census.returned.entry(pc).or_default().extend(entries),
                },
            }
        }
    }
    census.returned.retain(|pc, _| !census.live.contains(pc));
    census
}

fn return_entries(
    fns: &[Function<'_>],
    callers: &BTreeMap<u64, Vec<(usize, u64)>>,
    entry: u64,
    t: u32,
) -> Option<BTreeSet<u64>> {
    let mut seen = BTreeSet::new();
    let mut todo = vec![entry];
    while let Some(e) = todo.pop() {
        if !seen.insert(e) {
            continue;
        }
        for &(i, ret) in callers.get(&e).into_iter().flatten() {
            match walk(&fns[i], t, ret) {
                Use::Used => return None,
                Use::Returned => todo.push(fns[i].entry),
                Use::Dead => {}
            }
        }
    }
    Some(seen)
}

/// Whether `w` is `MSR FPSR, Xt`.
pub fn msr_fpsr(w: u32) -> bool {
    w & 0xffff_ffe0 == 0xd51b_4420
}

/// The most instructions between the read and the write of a
/// read-modify-write of FPSR.
const RMW_BETWEEN: u64 = 4;

/// Whether `w` is a logical operation (`AND`, `ORR`, `EOR`, `BIC`, `ORN`,
/// `EON`, immediate or shifted register, without setting NZCV) that writes
/// only register `t`.
fn logical_into(w: u32, t: u32) -> bool {
    let imm = w & 0x1f80_0000 == 0x1200_0000;
    let reg = w & 0x1f00_0000 == 0x0a00_0000;
    (imm || reg) && (w >> 29) & 3 != 3 && w & 31 == t
}

/// The address of the `MSR FPSR` when the `MRS Xt, FPSR` at `pc` of `f` is
/// a read-modify-write: straight-line logical operations on `Xt` (at most
/// [`RMW_BETWEEN`]) lead to `MSR FPSR, Xt`, and `Xt` is dead after it, so the
/// read's value reaches nothing but FPSR again (`feraiseexcept`,
/// `feclearexcept`, a soft-float library raising inexact). Such a read
/// observes nothing: a later read sees the flags from before it changed by
/// the write, so the write does not end a flags-live region either.
pub fn rmw_write(f: &Function<'_>, pc: u64) -> Option<u64> {
    let t = mrs_fpsr((f.raw)(pc))?;
    if t == 31 {
        return None;
    }
    let mut at = pc;
    for _ in 0..=RMW_BETWEEN {
        let b = (*f.insts.get(&at)?)?;
        let next = at + 4;
        if !matches!((b.exit.flow, b.exit.next), (Flow::Jump, Next::Const(n)) if n == next) {
            return None;
        }
        let w = (f.raw)(next);
        f.insts.get(&next).copied().flatten()?;
        if msr_fpsr(w) {
            return (w & 31 == t && walk(f, t, next + 4) == Use::Dead).then_some(next);
        }
        if !logical_into(w, t) {
            return None;
        }
        at = next;
    }
    None
}

/// Whether block `b` may raise FP exception flags: an FP operation other
/// than negation and absolute value (sign-bit operations), flags an IR-built
/// operation raises, or an FP guard whose slow path runs the exact layer.
pub fn raises(b: &Block) -> bool {
    use relift_ir::FpOp;
    b.insts.iter().any(|i| match &i.op {
        Op::Fp(op, _) => !matches!(op, FpOp::Neg | FpOp::Abs),
        Op::Intrinsic(call) => call.name == crate::lift::system::FP_RAISE,
        Op::Guard(_, code) => {
            *code == crate::lift::sail::SLOW_FPCR
                || *code == crate::lift::sail::SLOW_FPCR_FZ
                || *code == crate::lift::sail::SLOW_FLAGS
        }
        _ => false,
    })
}

/// What [`summarize`] needs to know about the rest of the program.
pub struct Context<'a> {
    /// Whether an address is a function entry.
    pub is_entry: &'a dyn Fn(u64) -> bool,
    /// The targets of the computed call or jump at an address, when the
    /// build resolved them (a transfer through a loader-filled slot).
    pub resolved: &'a dyn Fn(u64) -> Option<Vec<u64>>,
    /// Whether a call to an entry may come back to its return point from
    /// elsewhere (`setjmp`).
    pub resume_point: &'a dyn Fn(u64) -> bool,
    /// The program start, if it is in this module: its entry and the
    /// registers the runtime sets before it enters there.
    pub start: Option<(u64, &'a [(relift_ir::Reg, u128)])>,
    /// The saved and restored FP environments ([`fenv`]), when the build
    /// turned that rule on.
    pub env: Option<&'a fenv::EnvCx<'a>>,
    /// The landing pads that serve the call at an address: where an
    /// exception thrown through that call enters the function.
    pub pads: &'a dyn Fn(u64) -> Vec<u64>,
}

fn sext(v: u128, w: relift_ir::Width) -> u128 {
    let s = 128 - w.bits();
    (((v << s) as i128) >> s) as u128
}

/// The value of instruction `i` of `b` from the known values `vals` of
/// earlier ones and the known registers `regs`; `None` when unknown.
fn fold(
    b: &Block,
    i: usize,
    vals: &[Option<u128>],
    regs: &BTreeMap<relift_ir::Reg, u128>,
) -> Option<u128> {
    use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
    use relift_ir::{ExtKind, Width};
    let inst = &b.insts[i];
    let v = |x: relift_ir::Value| vals.get(x.index()).copied().flatten();
    let wd = |x: relift_ir::Value| b.width_of(x).unwrap_or(Width::W1);
    let w = inst.width?;
    let r = match inst.op {
        Op::Const(c) => c.get(),
        Op::Get(r) => *regs.get(&r)?,
        Op::Un(op, a) => eval_un(op, v(a)?, w),
        Op::Bin(op, a, c) => eval_bin(op, v(a)?, v(c)?, w),
        Op::Cmp(op, a, c) => u128::from(eval_cmp(op, v(a)?, v(c)?, wd(a))),
        Op::Select(c, a, d) => {
            if v(c)? != 0 {
                v(a)?
            } else {
                v(d)?
            }
        }
        Op::Ext(ExtKind::Zero, a) => v(a)?,
        Op::Ext(ExtKind::Sign, a) => sext(v(a)?, wd(a)),
        Op::Extract(a, lo) => v(a)? >> lo,
        Op::Concat(h, l) => (v(h)? << wd(l).bits()) | v(l)?,
        _ => return None,
    };
    Some(r & w.mask())
}

/// The instructions of `f` that can run when it is entered with the
/// registers `known` holding the given values and from nowhere else: a
/// forward propagation of known register values, which follows only the
/// taken side of a branch whose condition it knows. A call, a trap or a
/// merge of paths that disagree forgets the values it cannot keep. An
/// instruction that no other one of `f` can reach (a landing pad) is
/// entered with nothing known; one that failed to lift ends the thread.
pub fn reachable(
    f: &Function<'_>,
    tables: &BTreeMap<u64, Vec<u64>>,
    known: &[(relift_ir::Reg, u128)],
) -> BTreeSet<u64> {
    let mut ins: BTreeMap<u64, BTreeMap<relift_ir::Reg, u128>> = BTreeMap::new();
    ins.insert(f.entry, known.iter().copied().collect());
    let mut work = vec![f.entry];
    let mut reached = BTreeSet::new();
    for (&pc, b) in &f.insts {
        let Some(b) = b else { continue };
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => {}
            (Flow::Call { ret }, n) => {
                reached.insert(ret);
                if let Next::Const(t) = n {
                    reached.insert(t);
                }
            }
            (_, Next::Const(t)) => {
                reached.insert(t);
            }
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                reached.extend([taken, not_taken]);
            }
            (_, Next::Dynamic(_)) => {
                reached.extend(tables.get(&pc).into_iter().flatten().copied());
            }
        }
    }
    for &pc in f.insts.keys() {
        if pc != f.entry && !reached.contains(&pc) {
            ins.insert(pc, BTreeMap::new());
            work.push(pc);
        }
    }
    while let Some(pc) = work.pop() {
        let Some(Some(b)) = f.insts.get(&pc) else {
            continue;
        };
        let regs = ins[&pc].clone();
        let mut vals = Vec::with_capacity(b.insts.len());
        for i in 0..b.insts.len() {
            let v = fold(b, i, &vals, &regs);
            vals.push(v);
        }
        let mut out = regs.clone();
        for inst in &b.insts {
            if let Op::Set(r, v) = inst.op {
                match vals.get(v.index()).copied().flatten() {
                    Some(c) => out.insert(r, c),
                    None => out.remove(&r),
                };
            }
        }
        let mut succs = Vec::new();
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => {}
            (Flow::Call { ret }, _) => {
                out.clear();
                succs.push(ret);
            }
            (flow, Next::Const(t)) => {
                if flow != Flow::Jump {
                    out.clear();
                }
                succs.push(t);
            }
            (
                flow,
                Next::Select {
                    cond,
                    taken,
                    not_taken,
                },
            ) => {
                let c = vals.get(cond.index()).copied().flatten();
                if flow != Flow::Jump {
                    out.clear();
                }
                match c {
                    Some(0) => succs.push(not_taken),
                    Some(_) => succs.push(taken),
                    None => succs.extend([taken, not_taken]),
                }
            }
            (_, Next::Dynamic(_)) => match tables.get(&pc) {
                Some(ts) => succs.extend(ts.iter().copied()),
                None => return f.insts.keys().copied().collect(),
            },
        }
        for s in succs {
            if !f.insts.contains_key(&s) {
                continue;
            }
            match ins.get_mut(&s) {
                None => {
                    ins.insert(s, out.clone());
                    work.push(s);
                }
                Some(e) => {
                    let n = e.len();
                    e.retain(|r, v| out.get(r) == Some(v));
                    if e.len() != n {
                        work.push(s);
                    }
                }
            }
        }
    }
    ins.into_keys().collect()
}

/// One instruction's edges: successors in the function and what leaves it.
fn edges(
    f: &Function<'_>,
    tables: &BTreeMap<u64, Vec<u64>>,
    cx: &Context<'_>,
    pc: u64,
    b: &Block,
) -> (Vec<u64>, region::End) {
    use region::{End, Targets};
    let inside = |t: u64| f.insts.contains_key(&t);
    let mut succs = Vec::new();
    let mut out = Vec::new();
    let mut unknown = false;
    let mut to = |t: u64, succs: &mut Vec<u64>| {
        if inside(t) {
            succs.push(t);
        } else if (cx.is_entry)(t) {
            out.push(t);
        } else {
            unknown = true;
        }
    };
    let end = match b.exit.flow {
        Flow::Return => End::Return,
        Flow::Call { ret } => {
            if inside(ret) {
                succs.push(ret);
            }
            let t = match b.exit.next {
                Next::Const(t) => Targets::Known(vec![t]),
                _ => (cx.resolved)(pc).map_or(Targets::Unknown, Targets::Known),
            };
            return (succs, End::Call(t));
        }
        Flow::Jump | Flow::Trap(_) => {
            match b.exit.next {
                Next::Const(t) => to(t, &mut succs),
                Next::Select {
                    taken, not_taken, ..
                } => {
                    to(taken, &mut succs);
                    to(not_taken, &mut succs);
                }
                Next::Dynamic(_) => match tables.get(&pc) {
                    Some(ts) => ts.iter().for_each(|&t| to(t, &mut succs)),
                    None => match (cx.resolved)(pc) {
                        Some(ts) => out.extend(ts),
                        None => unknown = true,
                    },
                },
            }
            End::Fall
        }
    };
    let end = if unknown {
        End::Exit(Targets::Unknown)
    } else if !out.is_empty() {
        End::Exit(Targets::Known(out))
    } else {
        end
    };
    (succs, end)
}

/// The region analysis view of `f`, with jump tables `tables`, whose live
/// reads are `reads`.
pub fn summarize(
    f: &Function<'_>,
    tables: &BTreeMap<u64, Vec<u64>>,
    reads: &BTreeSet<u64>,
    cx: &Context<'_>,
) -> region::Func {
    use region::{Bb, End, Func, Targets};
    struct I {
        pc: u64,
        succs: Vec<u64>,
        end: End,
        fp: bool,
        writes: bool,
    }
    let mut insts = Vec::with_capacity(f.insts.len());
    let mut foreign = BTreeSet::new();
    // By landing pad: the calls it serves.
    let mut thrown: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
    // The write of a read-modify-write raises or clears flags and keeps the
    // rest, so a region goes on before it.
    let rmw: BTreeSet<u64> = f.insts.keys().filter_map(|&pc| rmw_write(f, pc)).collect();
    for (&pc, b) in &f.insts {
        let Some(b) = b else {
            // It reports itself as undefined and ends the thread.
            insts.push(I {
                pc,
                succs: Vec::new(),
                end: End::Fall,
                fp: false,
                writes: false,
            });
            continue;
        };
        let (succs, end) = edges(f, tables, cx, pc, b);
        if let (End::Call(Targets::Known(ts)), Flow::Call { ret }) = (&end, b.exit.flow)
            && ts.iter().any(|&t| (cx.resume_point)(t))
        {
            foreign.insert(ret);
        }
        if let Flow::Call { .. } = b.exit.flow {
            for p in (cx.pads)(pc) {
                if f.insts.contains_key(&p) {
                    thrown.entry(p).or_default().push(pc);
                }
            }
        }
        let w = (f.raw)(pc);
        insts.push(I {
            pc,
            succs,
            end,
            fp: raises(b) || rmw.contains(&pc),
            writes: msr_fpsr(w) && !rmw.contains(&pc),
        });
    }
    let mut npreds: BTreeMap<u64, usize> = BTreeMap::new();
    for i in &insts {
        for &s in &i.succs {
            *npreds.entry(s).or_default() += 1;
        }
    }
    // A block starts at the entry, a read, a foreign point, a join, a
    // branch target, or after an instruction that does more than fall
    // through to the next one.
    let mut leaders = BTreeSet::from([f.entry]);
    let mut prev_falls: Option<u64> = None;
    for (k, i) in insts.iter().enumerate() {
        let n = npreds.get(&i.pc).copied().unwrap_or(0);
        if prev_falls != Some(i.pc)
            || n != 1
            || reads.contains(&i.pc)
            || foreign.contains(&i.pc)
            || thrown.contains_key(&i.pc)
        {
            leaders.insert(i.pc);
        }
        let next = insts.get(k + 1).map(|j| j.pc);
        prev_falls = (i.end == End::Fall && i.succs.len() == 1 && Some(i.succs[0]) == next)
            .then(|| i.succs[0]);
    }
    // The entry block comes first, even when code below the entry belongs
    // to the function.
    let order: Vec<u64> = std::iter::once(f.entry)
        .chain(leaders.iter().copied().filter(|&a| a != f.entry))
        .collect();
    let index: BTreeMap<u64, usize> = order.iter().enumerate().map(|(k, &a)| (a, k)).collect();
    let live = match cx.start {
        Some((e, regs)) if e == f.entry => Some(reachable(f, tables, regs)),
        _ => None,
    };
    let mut blocks: Vec<Bb> = order
        .iter()
        .map(|&a| Bb {
            start: a,
            fp: false,
            fp_tail: false,
            writes: false,
            succs: Vec::new(),
            end: End::Fall,
            foreign: foreign.contains(&a),
            start_dead: live.as_ref().is_some_and(|l| !l.contains(&a)),
            thrown: Vec::new(),
        })
        .collect();
    let mut cur = 0;
    for i in insts {
        if let Some(&k) = index.get(&i.pc) {
            cur = k;
        }
        let blk = &mut blocks[cur];
        blk.fp |= i.fp;
        if i.writes {
            blk.writes = true;
            blk.fp_tail = false;
        }
        blk.fp_tail |= i.fp;
        blk.succs = i
            .succs
            .iter()
            .filter_map(|s| index.get(s).copied())
            .collect();
        blk.end = i.end;
    }
    let reads = reads
        .iter()
        .filter_map(|r| index.get(r).map(|&k| (*r, k)))
        .collect();
    let block_of = |pc: u64| {
        leaders
            .range(..=pc)
            .next_back()
            .and_then(|l| index.get(l).copied())
    };
    for (p, sites) in &thrown {
        if let Some(&k) = index.get(p) {
            let mut from: Vec<usize> = sites.iter().filter_map(|&s| block_of(s)).collect();
            from.sort_unstable();
            from.dedup();
            blocks[k].thrown = from;
        }
    }
    let windows = cx.env.map_or_else(Vec::new, |env| {
        fenv::windows(f, tables, env)
            .into_iter()
            .filter_map(|w| {
                let s = block_of(w.save)?;
                let r = w.restores.iter().filter_map(|&r| block_of(r)).collect();
                Some((s, r))
            })
            .collect()
    });
    Func {
        entry: f.entry,
        blocks,
        reads,
        windows,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cpu::{Cpu, Va};
    use crate::decode::Features;
    use crate::lift::lift;

    const ALL: Cpu = Cpu::new(Features::ALL, Va::BITS39);

    fn func<'a>(
        entry: u64,
        words: &'a [u32],
        blocks: &'a [Block],
        raw: &'a dyn Fn(u64) -> u32,
    ) -> Function<'a> {
        let insts = (0..words.len())
            .map(|i| (entry + 4 * i as u64, Some(&blocks[i])))
            .collect();
        Function { entry, insts, raw }
    }

    fn lift_all(base: u64, words: &[u32]) -> Vec<Block> {
        words
            .iter()
            .enumerate()
            .map(|(i, w)| lift(*w, base + 4 * i as u64, &ALL).expect("lifts"))
            .collect()
    }

    fn observed_reads(
        fns: &[Function<'_>],
        escaped: BTreeSet<u64>,
        starts: BTreeSet<u64>,
        exported: &[u64],
    ) -> Vec<u64> {
        let census = fpsr_read_census(fns);
        let mut candidates = census.live;
        candidates.extend(census.returned.keys().copied());
        let cx = Context {
            is_entry: &|a| fns.iter().any(|f| f.entry == a),
            resolved: &|_| None,
            resume_point: &|_| false,
            start: None,
            env: None,
            pads: &|_| Vec::new(),
        };
        let mut p = region::Program {
            fns: fns
                .iter()
                .map(|f| summarize(f, &BTreeMap::new(), &candidates, &cx))
                .collect(),
            escaped,
            starts,
        };
        p.resolve_return_observations(&census.returned, exported.iter().copied());
        p.fns
            .iter()
            .flat_map(|f| f.reads.iter().map(|r| r.0))
            .collect()
    }

    fn live_fpsr_reads(fns: &[Function<'_>]) -> Vec<u64> {
        observed_reads(fns, BTreeSet::new(), BTreeSet::new(), &[])
    }

    const RET: u32 = 0xd65f_03c0;

    #[test]
    fn a_read_overwritten_before_use_is_dead() {
        // mrs x1, fpsr; mov x1, #0; ret
        let w = [0xd53b_4421, 0xd280_0001, RET];
        let b = lift_all(0x1000, &w);
        let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
        assert!(live_fpsr_reads(&[func(0x1000, &w, &b, &raw)]).is_empty());
    }

    #[test]
    fn a_read_that_is_stored_is_live() {
        // mrs x1, fpsr; str x1, [x0]; ret
        let w = [0xd53b_4421, 0xf900_0001, RET];
        let b = lift_all(0x1000, &w);
        let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
        assert_eq!(live_fpsr_reads(&[func(0x1000, &w, &b, &raw)]), vec![0x1000]);
    }

    #[test]
    fn a_returned_read_counts_only_when_a_caller_uses_it() {
        // callee at 0x2000: mrs x0, fpsr; ret
        let cw = [0xd53b_4420, RET];
        let cb = lift_all(0x2000, &cw);
        // caller A at 0x1000: bl 0x2000; mov x0, #0; ret (drops it)
        let aw = [0x9400_0400, 0xd280_0000, RET];
        let ab = lift_all(0x1000, &aw);
        // caller B at 0x3000: bl 0x2000; str x0, [x1]; ret (uses it)
        let bw = [0x97ff_fc00, 0xf900_0020, RET];
        let bb = lift_all(0x3000, &bw);
        let raw = |pc: u64| match pc {
            0x1000..0x2000 => aw[((pc - 0x1000) / 4) as usize],
            0x2000..0x3000 => cw[((pc - 0x2000) / 4) as usize],
            _ => bw[((pc - 0x3000) / 4) as usize],
        };
        let callee = func(0x2000, &cw, &cb, &raw);
        let a = func(0x1000, &aw, &ab, &raw);
        assert!(live_fpsr_reads(&[a, callee]).is_empty());
        let callee = func(0x2000, &cw, &cb, &raw);
        let a = func(0x1000, &aw, &ab, &raw);
        let b = func(0x3000, &bw, &bb, &raw);
        assert_eq!(live_fpsr_reads(&[a, callee, b]), vec![0x2000]);
    }

    #[test]
    fn a_direct_dropper_does_not_cancel_an_unresolved_caller() {
        let cw = [0xd53b_4420, 0xd53b_4421, RET];
        let aw = [0x9400_0400, 0xd280_0000, 0xd280_0001, RET];
        let bw = [0xd63f_0040, 0xf900_0060, 0xf900_0461, RET];
        let cb = lift_all(0x2000, &cw);
        let ab = lift_all(0x1000, &aw);
        let bb = lift_all(0x3000, &bw);
        let raw = |pc: u64| {
            let i = ((pc & 0xfff) / 4) as usize;
            match pc & !0xfff {
                0x1000 => aw[i],
                0x2000 => cw[i],
                _ => bw[i],
            }
        };
        assert_eq!(
            live_fpsr_reads(&[
                func(0x1000, &aw, &ab, &raw),
                func(0x2000, &cw, &cb, &raw),
                func(0x3000, &bw, &bb, &raw),
            ]),
            [0x2000, 0x2004]
        );
    }

    /// mrs x8, fpsr; orr x8, x8, #0x10; msr fpsr, x8; mov w0, wzr; ret: a
    /// soft-float library raising inexact.
    const RAISE_IXC: [u32; 5] = [0xd53b_4428, 0xb27c_0108, 0xd51b_4428, 0x2a1f_03e0, RET];

    #[test]
    fn a_read_modify_write_of_fpsr_is_not_a_read() {
        let one = |w: &[u32]| {
            let b = lift_all(0x1000, w);
            let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
            live_fpsr_reads(&[func(0x1000, w, &b, &raw)])
        };
        assert!(one(&RAISE_IXC).is_empty());
        // feraiseexcept: and w0, w0, #0x1f; mrs x1, fpsr; orr w1, w1, w0;
        // msr fpsr, x1; mov w0, #0; ret.
        let raise = [
            0x1200_1000,
            0xd53b_4421,
            0x2a00_0021,
            0xd51b_4421,
            0x5280_0000,
            RET,
        ];
        assert_eq!(one(&raise), vec![0x1004]);
        let mut discarded = raise.to_vec();
        discarded.insert(discarded.len() - 1, 0x5280_0001);
        assert!(one(&discarded).is_empty());
        // feclearexcept: the same with bic w1, w1, w0.
        let mut clear = raise;
        clear[2] = 0x0a20_0021;
        assert_eq!(one(&clear), vec![0x1004]);
        discarded[2] = clear[2];
        assert!(one(&discarded).is_empty());
        // The value is also stored after the write: str x8, [x0].
        let mut kept = RAISE_IXC;
        kept[3] = 0xf900_0008;
        assert_eq!(one(&kept), vec![0x1000]);
        // ands sets NZCV from the flags, which a branch may use.
        let mut tested = raise;
        tested[2] = 0x6a00_0021;
        assert_eq!(one(&tested), vec![0x1004]);
        // The write takes another register (msr fpsr, x2), and the orr
        // before it uses the read.
        let mut other = raise;
        other[3] = 0xd51b_4422;
        assert_eq!(one(&other), vec![0x1004]);
    }

    #[test]
    fn a_landing_pad_block_records_the_calls_it_serves() {
        // 0x1000: bl 0x2000; ret; 0x1008 (the pad of the call): mrs x0,
        // fpsr; ret.
        let w = [0x9400_0400, RET, 0xd53b_4420, RET];
        let b = lift_all(0x1000, &w);
        let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
        let is_entry = |a: u64| a == 0x2000;
        let resolved = |_: u64| None;
        let resume_point = |_: u64| false;
        let pads = |pc: u64| {
            if pc == 0x1000 {
                vec![0x1008]
            } else {
                Vec::new()
            }
        };
        let cx = Context {
            is_entry: &is_entry,
            resolved: &resolved,
            resume_point: &resume_point,
            start: None,
            env: None,
            pads: &pads,
        };
        let s = summarize(
            &func(0x1000, &w, &b, &raw),
            &BTreeMap::new(),
            &BTreeSet::from([0x1008]),
            &cx,
        );
        let pad = s
            .blocks
            .iter()
            .find(|b| b.start == 0x1008)
            .expect("the pad block");
        let call = s
            .blocks
            .iter()
            .position(|b| b.start == 0x1000)
            .expect("the call");
        assert_eq!(pad.thrown, vec![call]);
    }

    #[test]
    fn the_write_of_a_read_modify_write_raises_and_ends_no_region() {
        let is_entry = |_: u64| false;
        let resolved = |_: u64| None;
        let resume_point = |_: u64| false;
        let cx = Context {
            is_entry: &is_entry,
            resolved: &resolved,
            resume_point: &resume_point,
            start: None,
            env: None,
            pads: &|_| Vec::new(),
        };
        let summary = |w: &[u32]| {
            let b = lift_all(0x1000, w);
            let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
            summarize(
                &func(0x1000, w, &b, &raw),
                &BTreeMap::new(),
                &BTreeSet::new(),
                &cx,
            )
        };
        let s = summary(&RAISE_IXC);
        assert!(s.blocks.iter().all(|b| !b.writes));
        assert!(s.blocks.iter().any(|b| b.fp));
        // msr fpsr, xzr clears every flag: a write.
        let s = summary(&[0xd51b_443f, RET]);
        assert!(s.blocks.iter().any(|b| b.writes));
        // A caller of the raise does FP, calls it, then reads (mrs x1, fpsr;
        // str x1, [x0]): the region goes on before the raise to the FP.
        let caller = func_of(
            0x100,
            vec![
                bb(0x100, true, false, &[1], 0x300),
                bb(0x110, false, false, &[2], 0x200),
                region::Bb {
                    end: region::End::Return,
                    ..bb(0x120, false, false, &[], 0)
                },
            ],
        );
        let mut raise = summary(&RAISE_IXC);
        raise.entry = 0x200;
        for b in &mut raise.blocks {
            b.start = b.start - 0x1000 + 0x200;
        }
        let p = region::Program {
            fns: vec![
                caller,
                raise,
                func_of(
                    0x300,
                    vec![region::Bb {
                        end: region::End::Return,
                        ..bb(0x300, true, false, &[], 0)
                    }],
                ),
            ],
            escaped: BTreeSet::new(),
            starts: BTreeSet::new(),
        };
        let d = region::decide(&p);
        assert!(!d.program_wide());
        assert_eq!(d.regions[0].fp, BTreeSet::from([0x100, 0x200, 0x300]));
    }

    /// A region-view block that calls `call` (none when 0).
    fn bb(start: u64, fp: bool, writes: bool, succs: &[usize], call: u64) -> region::Bb {
        region::Bb {
            start,
            fp,
            fp_tail: fp && !writes,
            writes,
            succs: succs.to_vec(),
            end: if call == 0 {
                region::End::Fall
            } else {
                region::End::Call(region::Targets::Known(vec![call]))
            },
            foreign: false,
            thrown: Vec::new(),
            start_dead: false,
        }
    }

    /// A region-view function whose last block holds a live read.
    fn func_of(entry: u64, blocks: Vec<region::Bb>) -> region::Func {
        let last = blocks.len() - 1;
        let reads = if entry == 0x100 {
            vec![(blocks[last].start, last)]
        } else {
            Vec::new()
        };
        region::Func {
            entry,
            blocks,
            reads,
            windows: Vec::new(),
        }
    }

    /// rtld's entry: cmp x0, #0; b.ne exc; nop; nop; ret; exc: br x2.
    const START: [u32; 6] = [
        0xf100_001f,
        0x5400_0081,
        0xd503_201f,
        0xd503_201f,
        RET,
        0xd61f_0040,
    ];

    #[test]
    fn a_known_register_rules_out_the_branch_it_decides() {
        let b = lift_all(0x1000, &START);
        let raw = |pc: u64| START[((pc - 0x1000) / 4) as usize];
        let f = func(0x1000, &START, &b, &raw);
        let t = BTreeMap::new();
        let r = reachable(&f, &t, &[(regs::x(0), 0)]);
        assert_eq!(
            r.into_iter().collect::<Vec<_>>(),
            vec![0x1000, 0x1004, 0x1008, 0x100c, 0x1010]
        );
        // The other side's computed jump may land anywhere in the function.
        assert_eq!(reachable(&f, &t, &[(regs::x(0), 1)]).len(), START.len());
    }

    #[test]
    fn code_nothing_in_the_function_reaches_is_entered_from_outside() {
        let w = [
            START[0],
            START[1],
            START[2],
            START[3],
            RET,
            START[5],
            0xd503_201f,
            RET,
        ];
        let b = lift_all(0x1000, &w);
        let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
        let f = func(0x1000, &w, &b, &raw);
        let r = reachable(&f, &BTreeMap::new(), &[(regs::x(0), 0)]);
        assert!(!r.contains(&0x1014));
        assert!(r.contains(&0x1018) && r.contains(&0x101c));
    }

    #[test]
    fn an_unknown_register_keeps_every_path() {
        let b = lift_all(0x1000, &START);
        let raw = |pc: u64| START[((pc - 0x1000) / 4) as usize];
        let f = func(0x1000, &START, &b, &raw);
        let t = BTreeMap::new();
        assert_eq!(reachable(&f, &t, &[]).len(), START.len());
        // A value the code overwrites before the branch decides nothing.
        let w = [0xaa01_03e0, START[0], 0x5400_0061, START[2], RET, START[5]];
        let b = lift_all(0x1000, &w);
        let raw = |pc: u64| w[((pc - 0x1000) / 4) as usize];
        let f = func(0x1000, &w, &b, &raw);
        assert_eq!(reachable(&f, &t, &[(regs::x(0), 0)]).len(), w.len());
    }
}
