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
//! `CAL`/`JCAL` push the next instruction before branching; `PRET` and
//! `PLONGJMP` push their target without branching. `RET` and `LONGJMP`
//! consume their respective tokens. Shared returns use a selector, with
//! the guard tested before the selector jump. A push at two stack depths
//! or an unresolved target stops. An unguarded `KIL` ends its path, as Ryujinx's decoder and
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
    Ret,
    Longjmp,
}

/// What the pass found: which instructions run, where each pop goes and
/// which barrier each push uses.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Flow {
    /// Private temporary for isolated, initialized LMEMBASE transfers only.
    pub lmem_token: Option<u8>,
    /// Any instruction can be entered with a live stack. Do not specialize
    /// even another table: a jump can bypass its producers.
    pub dispatch: bool,
    /// Per instruction index: whether control reaches it.
    pub reached: Vec<bool>,
    /// Target of a pop with a single continuation.
    pub pops: BTreeMap<usize, usize>,
    /// Barrier (stack depth) and target index of each push.
    pub pushes: BTreeMap<usize, (u8, usize)>,
    /// Call site to callee; the corresponding push names the return site.
    pub calls: BTreeMap<usize, usize>,
    /// Guarded shared returns branch to an out-of-line selector jump.
    pub return_jumps: BTreeMap<usize, usize>,
    /// Absolute address of the first bundle when supplied by the caller.
    pub base: Option<u32>,
    /// Indices after an unguarded `KIL` that nothing else reaches: each
    /// lowers to an unguarded `EXIT`, so that the demoted invocation ends
    /// where the Maxwell thread did. An index may be one past the code.
    pub kil_exits: BTreeSet<usize>,
    /// The predicate that holds the condition code's carry flag (`pseudo::CC_C`), set in a program.
    pub cc: Option<u8>,
    /// The condition code tests (bit `t` for `Ccc` `t`) some reached instruction reads through the test's own
    /// predicate (see [`cc_read`]): every write of the code computes them again.
    pub cc_tests: u32,
    /// Whether some reached instruction reads the zero, sign or overflow flag, which a carry write
    /// (`IADD.CC`, `ISCADD.CC`) would also change and the lowering does not model.
    pub cc_znv: bool,
    /// The negated `IADD.CC`s whose carry and overflow flags no instruction reads (see [`zn_only_writes`]).
    pub cc_zn_only: BTreeSet<usize>,
    /// The index past the code of an `EXIT` the lowering adds, when a guarded `EXIT` on a condition code test
    /// becomes a branch there (guard and test both hold).
    pub tail_exit: Option<usize>,
    /// The indices of the `BRX`es control reaches, and for each the instruction indices it can jump to (see
    /// [`brx_cases`]).
    pub brx: BTreeMap<usize, Vec<usize>>,
    /// Per pop, every (stack depth, target index) of the entry some path pops (see [`Flow::selected`]).
    pub pop_sources: BTreeMap<usize, BTreeSet<(usize, usize)>>,
    /// The pops more than one push reaches: the stack depth whose selector register they jump through, and
    /// their targets. The pushes that write those selectors are in [`Flow::selecting`].
    pub selected: BTreeMap<usize, (usize, Vec<usize>)>,
    /// The pushes (instruction indices) whose entry some selected pop takes: they also write their depth's
    /// selector register with their target's address.
    pub selecting: BTreeSet<usize>,
    /// The first of the registers the selectors use (depth `d` uses `sel_base + d`), `None` when no pop is selected.
    pub sel_base: Option<u8>,
    /// The selector register slot (`sel_base + slot`) of each push in [`Flow::selecting`].
    pub push_slot: BTreeMap<usize, usize>,
    /// Per pop, each popped target with the targets still on the stack below it (see the nesting check).
    pub pop_rest: BTreeMap<usize, Vec<(usize, BTreeSet<usize>)>>,
    /// Per reached instruction, the instructions control can go to next (none at an end).
    pub succ: BTreeMap<usize, BTreeSet<usize>>,
    /// The instructions whose predicate destination no path reads before an unguarded write or the end (see
    /// [`dead_predicate_writes`]).
    pub dead_preds: BTreeSet<usize>,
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

/// How the lowering reads a condition code test.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CcRead {
    /// `F` (false) and `T` (true).
    Const(bool),
    /// One flag's predicate, negated when set: `EQU` is the zero flag, `NE` its negation, `SFT` and `SFF` the sign
    /// flag, `HS` and `LO` the carry, `OFT` and `OFF` the overflow (Ryujinx's `GetCondition`).
    Pred(u8, bool),
    /// A test of several flags, read from its own predicate (`pseudo::cc_test_pred`).
    Test(u8),
}

/// How the test `t` (Maxwell's `Ccc`, 0 to 31) is read; `None` for the `CSM` and `FCSM` tests, which read the
/// clip state of a primitive rather than the flags (envytools names them, Ryujinx gives them no meaning).
pub fn cc_read(t: u64) -> Option<CcRead> {
    use relift_gpu_nv::translate::pseudo::{CC_C, CC_N, CC_V, CC_Z};
    Some(match t {
        0 => CcRead::Const(false),
        15 => CcRead::Const(true),
        10 => CcRead::Pred(CC_Z, false),
        5 => CcRead::Pred(CC_Z, true),
        21 => CcRead::Pred(CC_N, false),
        18 => CcRead::Pred(CC_N, true),
        22 => CcRead::Pred(CC_C, false),
        17 => CcRead::Pred(CC_C, true),
        23 => CcRead::Pred(CC_V, false),
        16 => CcRead::Pred(CC_V, true),
        24..=29 => return None,
        t if t < 32 => CcRead::Test(t as u8),
        _ => return None,
    })
}

/// The condition code tests the reached instructions of `code` read (see [`Flow::cc_tests`] and
/// [`Flow::cc_znv`]): branches, exits, kills, pops and `CSETP` on a test other than `T` (an `EXIT.FCSM_TR` reads no
/// flag).
pub fn cc_reads(code: &[u8], reached: &[bool]) -> (u32, bool) {
    use relift_gpu_nv::translate::pseudo::CC_C;
    let (mut mask, mut znv) = (0u32, false);
    for s in crate::bundle::slots(code) {
        let k = index(s.at);
        if !reached.get(k).copied().unwrap_or(false) {
            continue;
        }
        let Some(i) = Inst::decode(s.word, s.at) else {
            continue;
        };
        if i.guard() != Some((7, true)) && i.op() == Op::Isetp && i.get("X") == Some(1) {
            znv = true;
            continue;
        }
        if i.guard() == Some((7, true))
            || !matches!(
                i.op(),
                Op::Bra
                    | Op::Brx
                    | Op::Jmp
                    | Op::Jmx
                    | Op::Exit
                    | Op::Kil
                    | Op::Sync
                    | Op::Brk
                    | Op::Cont
                    | Op::Ret
                    | Op::Longjmp
                    | Op::Csetp
                    | Op::Cset
            )
        {
            continue;
        }
        let Some(t) = i.get("Ccc") else {
            continue;
        };
        if i.op() == Op::Exit && t == CC_FCSM_TR {
            continue;
        }
        match cc_read(t) {
            Some(CcRead::Test(t)) => {
                mask |= 1 << t;
                znv = true;
            }
            Some(CcRead::Pred(p, _)) if p != CC_C => znv = true,
            _ => {}
        }
    }
    (mask, znv)
}

/// Whether `i` may read the condition code's carry or overflow flag: a test read through its own predicate or of
/// either flag (see [`cc_read`]), an extended form (`X`, `XMode`, a shift's `X` modes) other than `ISETP.X`
/// testing equality, inequality or a constant (which reads the zero flag only, Ryujinx's
/// `GetIntComparisonExtended`). An instruction that never runs reads nothing.
fn reads_carry(i: &Inst) -> bool {
    use relift_gpu_nv::translate::pseudo::{CC_C, CC_V};
    if i.guard() == Some((7, true)) {
        return false;
    }
    if i.op() == Op::Isetp && i.get("X") == Some(1) {
        return !matches!(i.get("IComp"), Some(0 | 2 | 5 | 7));
    }
    if i.get("X").is_some_and(|x| x != 0)
        || i.get("XMode").is_some_and(|x| x != 0)
        || i.get("XModeShf").is_some_and(|x| x & 2 != 0)
    {
        return true;
    }
    if i.op() == Op::Nop || (i.op() == Op::Exit && i.get("Ccc") == Some(CC_FCSM_TR)) {
        return false;
    }
    match i.get("Ccc").map(cc_read) {
        Some(Some(CcRead::Test(_)) | None) => true,
        Some(Some(CcRead::Pred(p, _))) => p == CC_C || p == CC_V,
        _ => false,
    }
}

/// The unguarded `IADD.CC` and `ISCADD.CC`, which write every flag (see `pseudo::IADD_FLAGS`).
fn writes_every_flag(i: &Inst) -> bool {
    matches!(i.op(), Op::Iadd | Op::Iscadd)
        && i.get("WriteCC") == Some(1)
        && i.guard() == Some((7, false))
}

/// The instructions control may go to after instruction `k` of `f`'s program, `None` where the pass does not
/// follow it (returns, calls, indexed and absolute jumps, a pop without a known target).
fn successors(insts: &[Option<Inst>], f: &Flow, k: usize) -> Option<Vec<usize>> {
    let i = insts[k].as_ref()?;
    let always = i.guard() == Some((7, false)) && i.get("Ccc").is_none_or(|t| t == 15);
    let mut out = Vec::new();
    match i.op() {
        Op::Bra => out.push(branch_target(i.at, i.word)?),
        Op::Exit | Op::Kil if always => return Some(out),
        Op::Exit | Op::Kil => {}
        Op::Sync | Op::Brk | Op::Cont => {
            if let Some(&t) = f.pops.get(&k) {
                out.push(t);
            } else {
                out.extend(f.pop_sources.get(&k)?.iter().map(|&(_, t)| t));
            }
        }
        Op::Ret | Op::Brx | Op::Jmx | Op::Jmp | Op::Cal | Op::Jcal | Op::Longjmp => return None,
        _ => return Some(vec![k + 1]),
    }
    if !always {
        out.push(k + 1);
    }
    Some(out)
}

/// The negated `IADD.CC`s (AvgMode NegA or NegB, no `.X`) of `code` whose carry and overflow flags no reader
/// sees: every path from each reaches an instruction that writes every flag again ([`writes_every_flag`]) or
/// ends before an instruction that reads either ([`reads_carry`]).
pub fn zn_only_writes(code: &[u8], f: &Flow) -> BTreeSet<usize> {
    let insts: Vec<Option<Inst>> = crate::bundle::slots(code)
        .map(|s| Inst::decode(s.word, s.at))
        .collect();
    let mut out = BTreeSet::new();
    for (k, i) in insts.iter().enumerate() {
        let Some(i) = i else {
            continue;
        };
        if !f.reached.get(k).copied().unwrap_or(false)
            || i.op() != Op::Iadd
            || i.get("WriteCC") != Some(1)
            || i.get("X") != Some(0)
            || matches!(i.get("AvgMode"), Some(0) | None)
        {
            continue;
        }
        let Some(mut todo) = successors(&insts, f, k) else {
            continue;
        };
        let mut seen = BTreeSet::new();
        let mut ok = true;
        while let Some(j) = todo.pop() {
            if j >= insts.len() || !seen.insert(j) {
                continue;
            }
            let Some(x) = insts[j].as_ref() else {
                ok = false;
                break;
            };
            if reads_carry(x) {
                ok = false;
                break;
            }
            if writes_every_flag(x) {
                continue;
            }
            let Some(next) = successors(&insts, f, j) else {
                ok = false;
                break;
            };
            todo.extend(next);
        }
        if ok {
            out.insert(k);
        }
    }
    out
}

/// The bytes of a program's constant bank 1 the key of a program with a `BRX` covers: its first [`BANK_WINDOW`]
/// bytes; a program whose bank is larger is refused by the runtime (its control section says how large). The scan and the runtime both take them, so a program whose bank differs has another key.
pub const BANK_WINDOW: usize = 0x200;

/// The cases of the `BRX` at instruction `k`: where it can jump, from the words of the bank window.
///
/// # Errors
///
/// The reason the cases are not known.
pub fn brx_cases(
    insts: &[Option<Inst>],
    k: usize,
    bank: &[u8],
) -> Result<Vec<usize>, &'static str> {
    table_cases(insts, k, bank, None).map(|t| t.0)
}

/// Whether `x` may stand between two steps of a `BRX` table form whose later step reads `reg`: it transfers no
/// control and writes at most one register, which is not `reg`. A compiler schedules unrelated arithmetic among the
/// steps; a program that fell back to the dispatch loop for it made the NVIDIA compiler spend minutes on one
/// pipeline.
fn leaves_register(x: &Inst, reg: u64) -> bool {
    let single = matches!(
        x.op(),
        Op::Mov
            | Op::Fadd
            | Op::Fmul
            | Op::Ffma
            | Op::Fmnmx
            | Op::Iadd
            | Op::Iadd3
            | Op::Iscadd
            | Op::Imnmx
            | Op::Lop
            | Op::Lop3
            | Op::Shl
            | Op::Shr
            | Op::Sel
            | Op::Xmad
            | Op::Mufu
    );
    match x.op() {
        Op::Nop | Op::Fsetp | Op::Isetp | Op::Psetp => true,
        _ => single && x.get("Dest").is_some_and(|d| d != reg),
    }
}

fn table_cases(
    insts: &[Option<Inst>],
    k: usize,
    bank: &[u8],
    code_base: Option<u32>,
) -> Result<(Vec<usize>, usize), &'static str> {
    let Some(i) = insts[k].as_ref() else {
        return Err("no Maxwell form matches a reachable word");
    };
    let imm = ((i.get("Imm24").unwrap_or(0) << 40) as i64) >> 40;
    let base = if i.op() == Op::Jmx {
        i.get("Imm32").unwrap() as i64 - i64::from(code_base.ok_or("JMX needs a guest code base")?)
    } else {
        offset(k) as i64 + 8 + imm
    };
    let word = |w: usize| -> Option<u32> {
        bank.get(4 * w..4 * w + 4)
            .map(|b| u32::from_le_bytes(b.try_into().expect("four")))
    };
    let target = |w: u32| -> Option<usize> {
        let a = i64::from(w) + base;
        let a = if i.op() == Op::Jmx {
            i64::from(a as u32)
        } else {
            a
        };
        if a < 0 || a % 8 != 0 {
            return None;
        }
        let a = if a % BUNDLE as i64 == 0 { a + 8 } else { a } as u64;
        let t = index(a);
        (t < insts.len() && insts[t].is_some()).then_some(t)
    };
    let table = (|| {
        let mut j = k;
        let mut step = |want: Op, reg: u64| -> Option<&Inst> {
            loop {
                j = j.checked_sub(1)?;
                let x = insts[j].as_ref()?;
                if x.op() == want && x.get("Dest") == Some(reg) {
                    return (x.guard() == Some((7, false))).then_some(x);
                }
                if !leaves_register(x, reg) {
                    return None;
                }
            }
        };
        let reg = i.get("SrcA")?;
        let ld = step(Op::Ldc, reg)?;
        let idx = ld.get("SrcA")?;
        let shl = step(Op::Shl, idx)?;
        let mn = step(Op::Imnmx, shl.get("SrcA")?)?;
        let ok = reg != 255
            && ld.get("LsSize") == Some(4)
            && ld.get("CbufSlot") == Some(1)
            && ld.get("AddressMode") == Some(0)
            && shl.get("SrcA") == Some(idx)
            && shl.get("Imm20") == Some(2)
            && mn.get("Signed") == Some(0)
            && mn.get("Imm20").is_some()
            && mn.get("SrcPred") == Some(7)
            && mn.get("SrcPredInv") == Some(0);
        ok.then(|| {
            (
                ld.get("CbufOffset").unwrap_or(0) as usize,
                mn.get("Imm20").unwrap_or(0) as usize,
                j,
            )
        })
    })();
    let mut cases = Vec::new();
    let (off, bound, start) = table.ok_or("BRX without a proven constant bank table")?;
    if off % 4 != 0 || off / 4 + bound + 1 > BANK_WINDOW / 4 {
        return Err("BRX table outside the constant bank window");
    }
    for e in 0..=bound {
        let w = word(off / 4 + e).ok_or("BRX table outside the constant bank window")?;
        cases.push(target(w).ok_or("BRX table entry that is not an instruction of the code")?);
    }
    cases.sort_unstable();
    cases.dedup();
    Ok((cases, start))
}

fn stop(i: &Inst, reason: &'static str) -> Stop {
    Stop {
        at: i.at,
        op: i.op(),
        src: i.enc.src,
        reason,
    }
}

/// The highest register any instruction of `code` names (0 for none; a vector access reaches up to three
/// registers beyond it, which the callers leave room for).
pub fn highest_register(code: &[u8]) -> usize {
    let mut top = 0;
    for s in crate::bundle::slots(code) {
        let Some(i) = crate::Inst::decode(s.word, s.at) else {
            continue;
        };
        for fld in i.form().fields() {
            if matches!(
                fld.name,
                "Dest" | "SrcA" | "SrcB" | "SrcC" | "SrcD" | "Dest2" | "Dest1" | "TexA" | "TexB"
            ) {
                let v = fld.get(s.word) as usize;
                if v < 255 {
                    top = top.max(v);
                }
            }
        }
    }
    top
}

/// The pass over `code` (whole bundles, from the first instruction).
///
/// # Errors
///
/// The first construct the pass does not resolve, with its reason.
pub fn flow(code: &[u8]) -> Result<Flow, Stop> {
    flow_with(code, None)
}

/// The pass over `code` as [`flow`], with the program's constant bank 1 window (see [`BANK_WINDOW`]) when it is
/// known. A proven table restricts the cases; otherwise use runtime dispatch.
///
/// # Errors
///
/// As [`flow`].
pub fn flow_with(code: &[u8], bank: Option<&[u8]>) -> Result<Flow, Stop> {
    flow_at(code, bank, None)
}

/// Normalize an absolute target to an instruction index in this program.
pub(super) fn absolute(i: &Inst, base: Option<u32>) -> Result<usize, &'static str> {
    let base = base.ok_or("absolute target needs a guest code base")?;
    let at = i
        .get("Imm32")
        .ok_or("no absolute immediate")?
        .checked_sub(u64::from(base))
        .ok_or("absolute target before the code")?;
    if at & 7 != 0 {
        return Err("unaligned absolute target");
    }
    Ok(index(if is_sched(at) { at + 8 } else { at }))
}

pub(super) fn flow_at(code: &[u8], bank: Option<&[u8]>, base: Option<u32>) -> Result<Flow, Stop> {
    let insts: Vec<Option<Inst>> = slots(code).map(|s| Inst::decode(s.word, s.at)).collect();
    let n = insts.len();
    let dispatch = || {
        Ok(Flow {
            base,
            reached: vec![true; n],
            dispatch: true,
            ..Flow::default()
        })
    };
    let mut f = Flow {
        base,
        reached: vec![false; n],
        ..Flow::default()
    };
    let mut kil_ends = Vec::new();
    let mut producers: BTreeMap<usize, BTreeSet<usize>> = BTreeMap::new();
    let mut seen: HashSet<(usize, Vec<(usize, Kind)>)> = HashSet::new();
    let mut work: Vec<(usize, Vec<(usize, Kind)>)> = vec![(0, Vec::new())];
    let past = |k: usize| Stop {
        at: offset(k),
        op: Op::Nop,
        src: Src::None,
        reason: "control runs past the code",
    };
    let mut entries = BTreeSet::new();
    let mut spans: BTreeMap<usize, usize> = BTreeMap::new();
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
        // A test the lowering reads; an instruction on a test runs only where it holds, like a guarded one.
        let modeled = i.get("Ccc").is_none_or(|c| cc_read(c).is_some());
        let guarded = guarded || !cc_t;
        let mut next = vec![(k + 1, stack.clone())];
        f.succ.entry(k).or_default();
        if never {
            f.succ.entry(k).or_default().insert(k + 1);
            work.extend(next);
            continue;
        }
        match i.op() {
            Op::Ssy | Op::Pbk | Op::Pcnt | Op::Pret | Op::Cal | Op::Jcal | Op::Plongjmp => {
                if i.get("Ca") == Some(1) {
                    return Err(stop(i, "push of a target in a constant bank"));
                }
                if i.get("Inc") == Some(0) {
                    return Err(stop(i, "call or pre-return with .NOINC"));
                }
                let t = if i.op() == Op::Jcal {
                    absolute(i, base).map_err(|why| stop(i, why))?
                } else {
                    branch_target(i.at, i.word)
                        .ok_or_else(|| stop(i, "push target outside the code"))?
                };
                let t = if matches!(i.op(), Op::Cal | Op::Jcal) {
                    f.calls.insert(k, t);
                    next[0].0 = t;
                    k + 1
                } else {
                    t
                };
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
                    Op::Pret | Op::Cal | Op::Jcal => Kind::Ret,
                    Op::Plongjmp => Kind::Longjmp,
                    _ => Kind::Cont,
                };
                next[0].1.push((k, kind));
            }
            Op::Sync | Op::Brk | Op::Cont | Op::Ret | Op::Longjmp => {
                if !modeled {
                    return Err(stop(i, "pop on a clip state test"));
                }
                let want = match i.op() {
                    Op::Sync => Kind::Sync,
                    Op::Brk => Kind::Brk,
                    Op::Ret => Kind::Ret,
                    Op::Longjmp => Kind::Longjmp,
                    _ => Kind::Cont,
                };
                let mut rest = stack.clone();
                let producer = loop {
                    match rest.pop() {
                        Some((site, kind)) if kind == want => break site,
                        Some(_) => {}
                        None => return Err(stop(i, "pop with no push of its kind")),
                    }
                };
                producers.entry(k).or_default().insert(producer);
                let t = f.pushes[&producer].1;
                let sources = f.pop_sources.entry(k).or_default();
                sources.insert((rest.len(), t));
                f.pop_rest
                    .entry(k)
                    .or_default()
                    .push((t, rest.iter().map(|e| f.pushes[&e.0].1).collect()));
                if let Some(x) = f.pops.insert(k, t)
                    && x != t
                    && guarded
                    && !matches!(i.op(), Op::Ret | Op::Longjmp)
                {
                    return Err(stop(
                        i,
                        "guarded pop that more than one push reaches (its selector jump takes no guard)",
                    ));
                }
                if !guarded {
                    next.clear();
                }
                next.push((t, rest));
            }
            Op::Bra | Op::Jmp | Op::Jmx if i.op() != Op::Jmx || i.get("SrcA") == Some(255) => {
                if !modeled {
                    return Err(stop(i, "branch on a clip state test"));
                }
                if i.get("Ca") == Some(1) || i.get("Lmt") == Some(1) || i.get("U") == Some(1) {
                    return Err(stop(i, "BRA with .CA, .LMT or .U"));
                }
                let t = if i.op() == Op::Bra {
                    branch_target(i.at, i.word)
                        .ok_or_else(|| stop(i, "branch target outside the code"))?
                } else {
                    absolute(i, base).map_err(|why| stop(i, why))?
                };
                if !guarded {
                    next.clear();
                }
                next.push((t, stack.clone()));
            }
            Op::Bpt if i.get("Bpt") != Some(5) => next.clear(),
            Op::Ide | Op::Rtt | Op::Stp => next.clear(),
            Op::Idp if !guarded => next.clear(),
            Op::Exit if i.get("Ccc") == Some(CC_FCSM_TR) => {}
            Op::Exit => {
                if !modeled {
                    return Err(stop(i, "EXIT on a clip state test other than FCSM_TR"));
                }
                if i.get("KeepRefCnt") == Some(1) {
                    return Err(stop(i, "EXIT.KEEPREFCOUNT"));
                }
                if !guarded {
                    next.clear();
                }
            }
            Op::Kil => {
                if !modeled {
                    return Err(stop(i, "KIL on a clip state test"));
                }
                if !guarded {
                    next.clear();
                    kil_ends.push(k);
                }
            }
            Op::Pexit | Op::Getcrsptr | Op::Setcrsptr => return dispatch(),
            Op::Jmx if base.is_none() => return Err(stop(i, "JMX needs a guest code base")),
            Op::Brx | Op::Jmx => {
                if guarded {
                    return dispatch();
                }
                let Some((cases, start)) =
                    bank.and_then(|bytes| table_cases(&insts, k, bytes, base).ok())
                else {
                    return dispatch();
                };
                spans.insert(k, start);
                f.brx.insert(k, cases.clone());
                next = cases.into_iter().map(|t| (t, stack.clone())).collect();
            }
            _ => {}
        }
        for (t, s) in next {
            if t >= n {
                return Err(past(t));
            }
            if t != k + 1 {
                entries.insert(t);
            }
            f.succ.entry(k).or_default().insert(t);
            work.push((t, s));
        }
    }
    for (&k, &start) in &spans {
        if entries.range(start + 1..=k).next().is_some() {
            return dispatch();
        }
    }
    let sources = std::mem::take(&mut f.pop_sources);
    let mut multi: BTreeMap<usize, BTreeSet<usize>> = BTreeMap::new();
    for (&k, set) in &sources {
        let targets: BTreeSet<usize> = set.iter().map(|x| x.1).collect();
        if targets.len() >= 2 {
            multi.insert(k, targets);
        }
    }
    let mut group: BTreeMap<usize, usize> = BTreeMap::new();
    let mut slots: Vec<BTreeSet<usize>> = Vec::new();
    for k in multi.keys() {
        let sites = &producers[k];
        let hit: Vec<usize> = (0..slots.len())
            .filter(|g| !slots[*g].is_disjoint(sites))
            .collect();
        let g = match hit.first() {
            Some(&g) => g,
            None => {
                slots.push(BTreeSet::new());
                slots.len() - 1
            }
        };
        for h in hit.iter().skip(1).rev() {
            let m = slots.remove(*h);
            slots[g].extend(m);
            for v in group.values_mut() {
                if *v == *h {
                    *v = g;
                } else if *v > *h {
                    *v -= 1;
                }
            }
        }
        slots[g].extend(sites.iter().copied());
        group.insert(*k, g);
    }
    for (&k, targets) in &multi {
        let g = group[&k];
        f.selected.insert(k, (g, targets.iter().copied().collect()));
    }
    for (g, sites) in slots.iter().enumerate() {
        for &k in sites {
            f.selecting.insert(k);
            f.push_slot.insert(k, g);
        }
    }
    if !slots.is_empty() {
        for (k, stack) in seen {
            if let Some(&g) = f.push_slot.get(&k)
                && stack
                    .iter()
                    .any(|(site, _)| slots[g].contains(site) && f.pushes[site].1 != f.pushes[&k].1)
            {
                return Err(stop(
                    insts[k].as_ref().expect("a reached push"),
                    "push would overwrite a live reconvergence selector",
                ));
            }
        }
    }
    f.pop_sources = sources;
    for k in kil_ends {
        if !f.reached.get(k + 1).copied().unwrap_or(false) {
            f.kil_exits.insert(k + 1);
        }
    }
    if insts.iter().flatten().any(|i| i.op() == Op::Setlmembase) {
        f.lmem_token = isolated_lmem_token(&insts, &f.reached, code);
    }
    Ok(f)
}

/// The predicate an instruction of the attribute class writes whose value no source defines: `AL2P`'s
/// destination predicate and, for `IPA.IDX`, the predicate field Mesa NAK encodes as a destination.
pub fn undefined_predicate(i: &Inst) -> Option<u8> {
    let p = match i.op() {
        Op::Al2p => i.get("DestPred"),
        Op::Ipa if i.get("Idx") == Some(1) => i.get("SrcPred"),
        _ => None,
    }?;
    (p != 7).then_some(p as u8)
}

/// Whether `i` reads predicate `p`: as its guard, a predicate source, or (`P2R`, `VOTE`) every predicate.
fn reads_predicate(i: &Inst, p: u8) -> bool {
    if matches!(i.op(), Op::P2r) {
        return true;
    }
    if i.guard().is_some_and(|g| g.0 == p) {
        return true;
    }
    if undefined_predicate(i).is_some() {
        return false;
    }
    ["SrcPred", "Src1Pred", "Src2Pred", "Ccpr"]
        .iter()
        .any(|f| i.get(f) == Some(u64::from(p)))
}

/// Whether `i` sets predicate `p` on every run: an unguarded compare, or a logic operation (Ryujinx's
/// EmitLopPredWrite writes it for every predicate operation), with `p` as a destination, or an
/// instruction of the attribute class with `p` as its undefined predicate (it overwrites it).
fn writes_predicate(i: &Inst, p: u8) -> bool {
    if i.guard().is_some_and(|g| g != (7, false)) {
        return false;
    }
    if undefined_predicate(i) == Some(p) {
        return true;
    }
    matches!(
        i.op(),
        Op::Isetp
            | Op::Fsetp
            | Op::Dsetp
            | Op::Hsetp2
            | Op::Psetp
            | Op::Csetp
            | Op::Vsetp
            | Op::Lop
            | Op::Lop3
    ) && ["DestPred", "DestPredInv"]
        .iter()
        .any(|f| i.get(f) == Some(u64::from(p)))
}

/// Where control can go after each instruction of a program entered at any instruction (`dispatch`): the next
/// instruction unless an unguarded `EXIT` or branch ends the path, a branch's or call's target, and every
/// instruction after a pop or an indirect jump, whose targets the pass did not resolve.
fn dispatch_succ(insts: &[Option<Inst>]) -> BTreeMap<usize, BTreeSet<usize>> {
    let n = insts.len();
    let mut succ = BTreeMap::new();
    for (k, i) in insts.iter().enumerate() {
        let Some(i) = i else {
            succ.insert(k, BTreeSet::new());
            continue;
        };
        let unguarded =
            i.guard().is_none_or(|g| g == (7, false)) && i.get("Ccc").is_none_or(|c| c == CC_T);
        let mut next: BTreeSet<usize> = BTreeSet::new();
        let direct = match i.op() {
            Op::Bra | Op::Cal if i.get("Ca") != Some(1) => branch_target(i.at, i.word),
            _ => None,
        };
        match i.op() {
            Op::Sync
            | Op::Brk
            | Op::Cont
            | Op::Ret
            | Op::Longjmp
            | Op::Brx
            | Op::Jmx
            | Op::Jmp
            | Op::Jcal => {
                next.extend(0..n);
            }
            Op::Bra | Op::Cal => match direct {
                Some(t) => {
                    next.insert(t);
                    if !(unguarded && i.op() == Op::Bra) {
                        next.insert(k + 1);
                    }
                }
                None => next.extend(0..n),
            },
            Op::Exit if unguarded && i.get("Ccc") != Some(CC_FCSM_TR) => {}
            _ => {
                next.insert(k + 1);
            }
        }
        next.retain(|&t| t < n);
        succ.insert(k, next);
    }
    succ
}

/// The reached instructions of `code` with an [`undefined_predicate`] that no path from them reads before an
/// instruction sets it on every run or the program ends. Leaving such a predicate unwritten cannot change the
/// program. In a program entered at any instruction (`dispatch`) the paths are those of [`dispatch_succ`].
pub fn dead_predicate_writes(code: &[u8], f: &Flow) -> BTreeSet<usize> {
    let insts: Vec<Option<Inst>> = slots(code).map(|s| Inst::decode(s.word, s.at)).collect();
    let mut out = BTreeSet::new();
    let owned;
    let succ = if f.dispatch {
        owned = dispatch_succ(&insts);
        &owned
    } else {
        &f.succ
    };
    for (k, i) in insts.iter().enumerate() {
        let (Some(i), true) = (i, f.reached.get(k).copied().unwrap_or(false)) else {
            continue;
        };
        let Some(p) = undefined_predicate(i) else {
            continue;
        };
        let mut seen = BTreeSet::new();
        let mut work: Vec<usize> = succ.get(&k).into_iter().flatten().copied().collect();
        let mut dead = true;
        while let Some(j) = work.pop() {
            if !seen.insert(j) {
                continue;
            }
            let Some(Some(x)) = insts.get(j) else {
                dead = false;
                break;
            };
            if reads_predicate(x, p) {
                dead = false;
                break;
            }
            if writes_predicate(x, p) {
                continue;
            }
            work.extend(succ.get(&j).into_iter().flatten().copied());
        }
        if dead {
            out.insert(k);
        }
    }
    out
}

/// Do not guess the initial base, address units, or its interaction with
/// local memory and calls. Only allow a straight-line transfer with an
/// unconditional SET before every GET, no local users and no selectors.
fn isolated_lmem_token(insts: &[Option<Inst>], reached: &[bool], code: &[u8]) -> Option<u8> {
    let mut initialized = false;
    for (inst, &live) in insts.iter().zip(reached) {
        if !live {
            continue;
        }
        match inst.as_ref()?.op() {
            Op::Setlmembase => initialized = true,
            Op::Getlmembase if initialized => {}
            Op::Mov | Op::Nop | Op::Ldg | Op::Stg | Op::Exit => {}
            _ => return None,
        }
    }
    let token = highest_register(code) + 8;
    (initialized && token < 255).then_some(token as u8)
}
