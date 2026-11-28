//! The control-flow pass: Maxwell's stack of reconvergence points
//! (`SSY`/`SYNC`, `PBK`/`BRK`, `PCNT`/`CONT`) resolved to plain branches.
//!
//! `SSY`, `PBK` and `PCNT` push a code offset and its kind on a per-thread
//! stack; `SYNC`, `BRK` and `CONT` pop entries until one of their own kind
//! and jump to it (a `BRK` unwinds the `SSY` entries above its `PBK`). For
//! one thread that is only a jump, so the pass walks every path from the
//! first instruction with its stack, as Ryujinx's decoder (MIT) propagates
//! the pushes into their pops, and gives each pop the one target every path
//! agrees on. The pop lowers to an SM86 `BRA` with the same guard; the push
//! to a `BSSY` on the barrier of its stack depth with the same target, which
//! tells the SM86 translator where the guest's lanes come together again.
//!
//! A pop that more than one push reaches, a push at two stack depths, a
//! condition code test, and any call, return or indirect jump stop with
//! their reason. An unguarded `KIL` ends its path, as Ryujinx's decoder and
//! the program walk take it; the SM86 `KILL` it lowers to demotes and goes
//! on, so the pass marks the instruction after it, when nothing else
//! reaches that, to end the invocation (see [`Flow::kil_exits`]).

use std::collections::{BTreeMap, BTreeSet, HashSet};

use crate::bundle::{BUNDLE, is_sched, slots};
use crate::form::{Op, Src};
use crate::inst::Inst;

use super::Stop;

/// The most stack states the walk visits.
const MAX_STATES: usize = 1 << 16;
/// Convergence barriers SM86 has (B0 to B15).
const BARRIERS: usize = 16;
/// The condition code test that always holds.
const CC_T: u64 = 15;

/// The condition code test `FCSM_TR` of an `EXIT`: true only in the
/// position-only pass the console's GPU may run a vertex program in before
/// the draw, never in the draw itself (see the `EXIT` row of the table).
pub const CC_FCSM_TR: u64 = 28;

/// The kind of a stack entry: which pop consumes it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Kind {
    Sync,
    Brk,
    Cont,
}

/// What the pass found: which instructions run, where each pop goes and
/// which barrier each push uses.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Flow {
    /// Per instruction index: whether control reaches it.
    pub reached: Vec<bool>,
    /// The target instruction index of each `SYNC`, `BRK` and `CONT`.
    pub pops: BTreeMap<usize, usize>,
    /// The barrier (stack depth) and target index of each `SSY`, `PBK` and
    /// `PCNT`.
    pub pushes: BTreeMap<usize, (u8, usize)>,
    /// Indices after an unguarded `KIL` that nothing else reaches: each
    /// lowers to an unguarded `EXIT`, so that the demoted invocation ends
    /// where the Maxwell thread did. An index may be one past the code.
    pub kil_exits: BTreeSet<usize>,
    /// The SM86 predicate that stands for the condition code's carry flag:
    /// the highest of P0 to P6 the program does not name (see
    /// [`free_predicate`]), `None` when it names all seven.
    pub cc: Option<u8>,
    /// The SM86 predicate that stands for the condition code's zero flag, negated (set where the last `ISET` or
    /// `FSET` that wrote the code gave a result that is not zero): the second highest of P0 to P6 the program does
    /// not name, `None` when fewer than two are free.
    pub nz: Option<u8>,
    /// The indices of the `BRX`es control reaches, and for each the instruction indices it can jump to: the one
    /// after it, then the head of each stretch of code nothing else reaches that follows the nearest `BRX` before
    /// it (see [`flow`]).
    pub brx: BTreeMap<usize, Vec<usize>>,
}

/// The highest predicate of P0 to P6 that no instruction of `code` names
/// in a predicate field (guards, destinations, sources). The lowering
/// keeps the condition code's carry flag there: Maxwell's `.CC` carry out
/// and `.X` carry in become an SM86 carry predicate, which no Maxwell
/// instruction can then see or change.
///
/// A vertex program's cull pass, the code up to its first unguarded
/// `EXIT.FCSM_TR`, computes its clip tests into predicates the draw never
/// reads (the exit is never taken, see [`CC_FCSM_TR`]), so its predicates do
/// not count.
pub fn free_predicate(code: &[u8]) -> Option<u8> {
    free_predicates(code).first().copied()
}

/// The predicates of P0 to P6 that no instruction names, highest first (see [`free_predicate`]).
pub fn free_predicates(code: &[u8]) -> Vec<u8> {
    let mut used = [false; 7];
    let slots: Vec<_> = crate::bundle::slots(code).collect();
    let cull_end = slots.iter().position(|s| {
        crate::Inst::decode(s.word, s.at).is_some_and(|i| {
            i.op() == Op::Exit
                && i.get("Ccc") == Some(CC_FCSM_TR)
                && i.guard().is_none_or(|g| g == (7, false))
        })
    });
    for (k, s) in slots.iter().enumerate() {
        if cull_end.is_some_and(|e| k <= e) {
            continue;
        }
        let Some(i) = crate::Inst::decode(s.word, s.at) else {
            continue;
        };
        for fld in i.form().fields() {
            if fld.name.contains("Pred") && !fld.name.ends_with("Inv") && fld.name != "PredicateOp"
            {
                let v = fld.get(s.word);
                if v < 7 {
                    used[v as usize] = true;
                }
            }
        }
    }
    (0..7u8).rev().filter(|&p| !used[usize::from(p)]).collect()
}

/// The instruction index of code offset `at` (scheduling words skipped).
pub fn index(at: u64) -> usize {
    let b = BUNDLE as u64;
    ((at / b) * 3 + (at % b) / 8 - 1) as usize
}

/// The code offset of instruction index `k`.
pub fn offset(k: usize) -> u64 {
    (k / 3 * BUNDLE + 8 + 8 * (k % 3)) as u64
}

/// The instruction index a relative branch at `at` with word `w` reaches:
/// the signed 24-bit offset (bits 20 to 43) after the instruction; a target
/// on a scheduling word runs the bundle's first instruction. `None` for a
/// negative or unaligned target.
pub fn branch_target(at: u64, w: u64) -> Option<usize> {
    let imm = (((w >> 20) & 0xff_ffff) as i64) << 40 >> 40;
    let t = at as i64 + 8 + imm;
    if t < 0 || t & 7 != 0 {
        return None;
    }
    let t = t as u64;
    Some(index(if is_sched(t) { t + 8 } else { t }))
}

/// The condition code test `NEU` (not equal or unordered).
pub const CC_NEU: u64 = 13;

/// Whether the branch at `k` tests `NEU` and the last instruction before it (in code order, within 64) that writes
/// the condition code is an `ISET` or `FSET`, whose result the code's zero flag then describes (see [`Flow::nz`]):
/// the one use of the code's tests the census game programs make. Any other writer, a carry for one, leaves flags
/// the lowering does not model, so the branch stops.
fn neu_after_set(insts: &[Option<Inst>], k: usize) -> bool {
    let Some(b) = insts[k].as_ref() else {
        return false;
    };
    if b.get("Ccc") != Some(CC_NEU) {
        return false;
    }
    insts[..k]
        .iter()
        .rev()
        .take(64)
        .flatten()
        .find(|i| i.op() != Op::Fsetp && i.get("WriteCC") == Some(1))
        .is_some_and(|i| matches!(i.op(), Op::Iset | Op::Fset))
}

/// Whether control never goes on to the next instruction after `i`.
fn ends_path(i: &Inst) -> bool {
    let (p, inv) = i.guard().unwrap_or((7, false));
    if p != 7 || inv {
        return false;
    }
    let cc_t = i.get("Ccc").is_none_or(|c| c == CC_T);
    match i.op() {
        Op::Bra | Op::Exit | Op::Sync | Op::Brk | Op::Cont => cc_t,
        Op::Brx => true,
        _ => false,
    }
}

/// The next case of a `BRX`: the first instruction no path reaches that follows one that ends its path, given to
/// the nearest reached `BRX` before it, as the translator's own `BRX` pass takes them (code that nothing else
/// reaches belongs to the jump before it). Nothing from the first branch to itself on, the filler at the end of a program, is a case.
fn next_brx_case(insts: &[Option<Inst>], f: &Flow) -> Option<(usize, usize)> {
    let spins = |m: usize| {
        insts[m]
            .as_ref()
            .is_some_and(|i| i.op() == Op::Bra && branch_target(i.at, i.word) == Some(m))
    };
    let end = (0..insts.len()).find(|&m| spins(m)).unwrap_or(insts.len());
    (1..end).find_map(|m| {
        let (Some(prev), Some(_)) = (insts[m - 1].as_ref(), insts[m].as_ref()) else {
            return None;
        };
        if f.reached[m] || !ends_path(prev) {
            return None;
        }
        f.brx.range(..m).next_back().map(|(k, _)| (*k, m))
    })
}

fn stop(i: &Inst, reason: &'static str) -> Stop {
    Stop {
        at: i.at,
        op: i.op(),
        src: i.enc.src,
        reason,
    }
}

/// The pass over `code` (whole bundles, from the first instruction).
///
/// # Errors
///
/// The first construct the pass does not resolve, with its reason.
pub fn flow(code: &[u8]) -> Result<Flow, Stop> {
    let insts: Vec<Option<Inst>> = slots(code).map(|s| Inst::decode(s.word, s.at)).collect();
    let n = insts.len();
    let mut f = Flow {
        reached: vec![false; n],
        ..Flow::default()
    };
    let mut kil_ends = Vec::new();
    let mut seen: HashSet<(usize, Vec<(usize, Kind)>)> = HashSet::new();
    let mut work: Vec<(usize, Vec<(usize, Kind)>)> = vec![(0, Vec::new())];
    let mut brx_stack: BTreeMap<usize, Vec<(usize, Kind)>> = BTreeMap::new();
    let past = |k: usize| Stop {
        at: offset(k),
        op: Op::Nop,
        src: Src::None,
        reason: "control runs past the code",
    };
    loop {
        while let Some((k, stack)) = work.pop() {
            if !seen.insert((k, stack.clone())) {
                continue;
            }
            if seen.len() > MAX_STATES {
                return Err(Stop {
                    at: offset(k),
                    op: Op::Nop,
                    src: Src::None,
                    reason: "more control stack states than the pass follows",
                });
            }
            let Some(i) = insts.get(k).ok_or_else(|| past(k))? else {
                return Err(Stop {
                    at: offset(k),
                    op: Op::Nop,
                    src: Src::None,
                    reason: "no Maxwell form matches a reachable word",
                });
            };
            f.reached[k] = true;
            let (p, inv) = i.guard().unwrap_or((7, false));
            let never = p == 7 && inv;
            let guarded = p != 7;
            let cc_t = i.get("Ccc").is_none_or(|c| c == CC_T);
            let mut next = vec![(k + 1, stack.clone())];
            if never {
                work.extend(next);
                continue;
            }
            match i.op() {
                Op::Ssy | Op::Pbk | Op::Pcnt => {
                    if i.get("Ca") == Some(1) {
                        return Err(stop(i, "push of a target in a constant bank"));
                    }
                    let t = branch_target(i.at, i.word)
                        .ok_or_else(|| stop(i, "push target outside the code"))?;
                    let depth = stack.len();
                    if depth >= BARRIERS {
                        return Err(stop(i, "control stack deeper than the SM86 barriers"));
                    }
                    match f.pushes.insert(k, (depth as u8, t)) {
                        Some((d, _)) if d as usize != depth => {
                            return Err(stop(i, "push at two control stack depths"));
                        }
                        _ => {}
                    }
                    let kind = match i.op() {
                        Op::Ssy => Kind::Sync,
                        Op::Pbk => Kind::Brk,
                        _ => Kind::Cont,
                    };
                    next[0].1.push((t, kind));
                }
                Op::Sync | Op::Brk | Op::Cont => {
                    if !cc_t {
                        return Err(stop(i, "pop on a condition code test"));
                    }
                    let want = match i.op() {
                        Op::Sync => Kind::Sync,
                        Op::Brk => Kind::Brk,
                        _ => Kind::Cont,
                    };
                    let mut rest = stack.clone();
                    let t = loop {
                        match rest.pop() {
                            Some((t, kind)) if kind == want => break t,
                            Some(_) => {}
                            None => return Err(stop(i, "pop with no push of its kind")),
                        }
                    };
                    if f.pops.insert(k, t).is_some_and(|x| x != t) {
                        return Err(stop(i, "pop that more than one push reaches"));
                    }
                    if !guarded {
                        next.clear();
                    }
                    next.push((t, rest));
                }
                Op::Bra => {
                    if !cc_t && !neu_after_set(&insts, k) {
                        return Err(stop(i, "branch on a condition code test"));
                    }
                    if i.get("Ca") == Some(1) || i.get("Lmt") == Some(1) || i.get("U") == Some(1) {
                        return Err(stop(i, "BRA with .CA, .LMT or .U"));
                    }
                    let t = branch_target(i.at, i.word)
                        .ok_or_else(|| stop(i, "branch target outside the code"))?;
                    if !guarded {
                        next.clear();
                    }
                    next.push((t, stack.clone()));
                }
                Op::Exit if i.get("Ccc") == Some(CC_FCSM_TR) => {}
                Op::Exit => {
                    if !cc_t {
                        return Err(stop(i, "EXIT on a condition code test"));
                    }
                    if i.get("KeepRefCnt") == Some(1) {
                        return Err(stop(i, "EXIT.KEEPREFCOUNT"));
                    }
                    if !guarded {
                        next.clear();
                    }
                }
                Op::Kil => {
                    if !cc_t {
                        return Err(stop(i, "KIL on a condition code test"));
                    }
                    if !guarded {
                        next.clear();
                        kil_ends.push(k);
                    }
                }
                Op::Cal | Op::Ret | Op::Pret | Op::Jcal => {
                    return Err(stop(i, "subroutine call or return"));
                }
                Op::Brx => {
                    if guarded || !cc_t || i.get("Ca") == Some(1) || i.get("Lmt") == Some(1) {
                        return Err(stop(
                            i,
                            "indirect jump that is guarded, on a condition code test, .CA or .LMT",
                        ));
                    }
                    f.brx.entry(k).or_insert_with(|| vec![k + 1]);
                    brx_stack.entry(k).or_insert_with(|| stack.clone());
                }
                Op::Jmp | Op::Jmx => {
                    return Err(stop(
                        i,
                        "indirect jump (its targets are in a constant bank)",
                    ));
                }
                Op::Longjmp | Op::Plongjmp | Op::Pexit | Op::Sam | Op::Ram | Op::Rtt | Op::Bpt => {
                    return Err(stop(i, "control instruction with no counterpart"));
                }
                _ => {}
            }
            for (t, s) in next {
                if t >= n {
                    return Err(past(t));
                }
                work.push((t, s));
            }
        }
        let Some((brx, head)) = next_brx_case(&insts, &f) else {
            break;
        };
        f.brx.entry(brx).or_default().push(head);
        work.push((head, brx_stack[&brx].clone()));
    }
    for k in kil_ends {
        if !f.reached.get(k + 1).copied().unwrap_or(false) {
            f.kil_exits.insert(k + 1);
        }
    }
    Ok(f)
}
