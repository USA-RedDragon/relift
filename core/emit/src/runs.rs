//! Guarded straight runs: a run of instructions that go on one to the next
//! without a sync point gets a copy without the frontend's run intrinsics
//! ([`Frontend::run_intrinsic`]), entered at the run's first instruction
//! when the frontend's guard ([`Frontend::run_guard`]) holds there. The
//! copy leaves for the per-instruction code wherever an instruction of it
//! would leave the run, so any other way into the run's instructions finds
//! the code it always had.

use std::collections::{BTreeMap, BTreeSet};

use relift_guest::Frontend;
use relift_ir::{Block, Flow, Next, Op};

use crate::Insn;
use crate::func::Env;
use crate::value::reg;

/// The most instructions in one run, which bounds the C a copy adds.
pub(crate) const MAX_RUN: usize = 32;

/// A guarded run: the index in the piece's instructions of its last
/// instruction, and the guard's C condition.
pub(crate) struct Run {
    pub(crate) last: usize,
    pub(crate) guard: String,
}

/// Whether the intrinsics of `b` are all run intrinsics, and whether it has one.
fn intrinsics(fe: &dyn Frontend, b: &Block) -> Option<bool> {
    let mut any = false;
    for i in &b.insts {
        if let Op::Intrinsic(c) = &i.op {
            if !fe.run_intrinsic(c.name) {
                return None;
            }
            any = true;
        }
    }
    Some(any)
}

/// Whether `b` goes on to the instruction right after it with no sync point.
fn goes_on(b: &Block) -> bool {
    matches!(b.exit.flow, Flow::Jump)
        && b.exit.next == Next::Const(b.pc + u64::from(b.len))
        && !b.insts.iter().any(|i| matches!(i.op, Op::Sync))
}

/// The addresses some instruction of the function reaches other than by
/// going on to the instruction right after it, and the function's entries:
/// a run starts at each of them.
fn heads(env: &Env<'_>, entries: &BTreeSet<u64>) -> BTreeSet<u64> {
    let mut out = if env.anywhere {
        BTreeSet::new()
    } else {
        entries.clone()
    };
    out.insert(env.f.entry);
    out.extend(env.extras.iter().copied());
    out.extend(env.resumes.iter().copied());
    out.extend(env.f.entries.keys().copied());
    out.extend(env.f.pads.iter().copied());
    for (&pc, b) in env.blocks {
        match b.exit.next {
            Next::Const(t) if !goes_on(b) => {
                out.insert(t);
            }
            Next::Const(_) => {}
            Next::Select {
                taken, not_taken, ..
            } => {
                out.extend([taken, not_taken]);
            }
            Next::Dynamic(_) => {
                out.extend(env.f.tables.get(&pc).into_iter().flatten().copied());
                out.extend(b.fall_through().map(|ft| ft.addr));
            }
        }
        if let Flow::Call { ret } = b.exit.flow {
            out.insert(ret);
        }
    }
    out
}

/// The guarded runs of the piece over the instructions `pcs`, by the index
/// of each run's first instruction. Empty when the frontend has no run
/// intrinsic in these instructions.
pub(crate) fn runs(env: &Env<'_>, pcs: &[u64], entries: &BTreeSet<u64>) -> BTreeMap<usize, Run> {
    let fe = env.fe;
    let mut out = BTreeMap::new();
    if env.alts.is_some() {
        return out;
    }
    let links = env.links;
    let member = |pc: u64| -> Option<(&Block, bool)> {
        let b = env.blocks.get(&pc)?;
        if !matches!(env.f.insts.get(&pc), Some(Insn::Lifted { .. }))
            || env.hooks_at(pc).is_some()
            || b.pc != pc
            || !matches!(b.exit.flow, Flow::Jump)
            || links.original.contains_key(&pc)
            || links.returns.contains_key(&pc)
            || links.tail_calls.contains_key(&pc)
            || links.guesses.contains_key(&pc)
            || links.external.contains(&pc)
            || links.guard_resume.contains_key(&pc)
        {
            return None;
        }
        Some((b, intrinsics(fe, b)?))
    };
    let flags: Vec<Option<(&Block, bool)>> = pcs.iter().map(|&pc| member(pc)).collect();
    if !flags.iter().flatten().any(|(_, any)| *any) {
        return out;
    }
    let starts = heads(env, entries);
    let mut k = 0;
    while k < pcs.len() {
        if flags[k].is_none() {
            k += 1;
            continue;
        }
        let mut e = k;
        while e + 1 < pcs.len()
            && e + 1 - k < MAX_RUN
            && flags[e].is_some_and(|(b, _)| goes_on(b) && b.pc + u64::from(b.len) == pcs[e + 1])
            && flags[e + 1].is_some()
            && !starts.contains(&pcs[e + 1])
        {
            e += 1;
        }
        let run: Vec<&Block> = flags[k..=e].iter().flatten().map(|(b, _)| *b).collect();
        if e > k
            && flags[k..=e].iter().flatten().any(|(_, any)| *any)
            && let Some(guard) = fe.run_guard(&run, reg)
        {
            out.insert(k, Run { last: e, guard });
        }
        k = e + 1;
    }
    out
}
