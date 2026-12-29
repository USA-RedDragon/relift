//! The ordered pixel lock of a fragment program: a software spin lock on
//! a per-pixel ticket (`S2R SR_ORDERING_TICKET`, `S2R SR_AFFINITY`), which
//! [`plan`] recognises whole and the lowering replaces with the
//! translator's `MXLOCK.BEGIN` and `MXLOCK.END` (an ordered pixel
//! interlock).
//!
//! The shape, as three subroutines called once each from the program's
//! straight path and one helper they share:
//!
//! * setup: `t = SR_ORDERING_TICKET`, `a = SR_AFFINITY`, the slot
//!   `(t & 0xff) | (a & 0xff) << 8`, its word `c[0][0x650] + 4 * slot`
//!   (64-bit, `ISCADD.CC` then `IADD.X`), the step `(t & 0xfe00) + 0x200`
//!   and the wanted count `t >> 16`;
//! * elect: the highest lane of the warp that is not a helper;
//! * wait: the elected lane loads the word (`LDG.E.CG`) until its high half
//!   is the wanted count, the other lanes waiting at the return;
//! * release: helpers return, `MEMBAR.VC`, and the highest active lane adds
//!   the step times the number of active lanes to the word (`RED.ADD`).
//!
//! Every instruction of the four is checked field by field and every
//! register and predicate by the value it holds (its role). The program's
//! own code may not read what the four write, nor write what they still
//! read, nor reach the slot base or any lock instruction other than through
//! the three calls; the calls run setup, wait and release in that order
//! exactly once on every path, with nothing that ends the program between
//! them.

use std::collections::{BTreeMap, BTreeSet};

use crate::bundle::slots;
use crate::form::{Op, Src};
use crate::inst::Inst;
use crate::program::Program;
use relift_gpu_nv::program::Stage;

use super::flow::{Flow, branch_target};

/// The calls of a recognised lock: setup (lowered to nothing), wait
/// (`MXLOCK.BEGIN`) and release (`MXLOCK.END`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Plan {
    pub setup: usize,
    pub wait: usize,
    pub release: usize,
}

type Why = &'static str;

const SR_ORDERING_TURN: u64 = 15;
const SR_AFFINITY: u64 = 28;
const SR_KILL: u64 = 19;
const SR_LANE: u64 = 0;
const RZ: u64 = 255;
const PT: u64 = 7;
const CC_T: u64 = 15;
const SLOT_BASE: u64 = 0x650 / 4;

/// The first reached instruction that reads the lock's slot base
/// `c[0][0x650]` or its high word directly; a program whose lock is
/// replaced may read it only in the lock.
pub fn slot_base_read(code: &[u8], f: &Flow, lock: &BTreeSet<usize>) -> Option<Inst> {
    insts(code).into_iter().enumerate().find_map(|(k, i)| {
        let i = i?;
        (f.reached.get(k).copied().unwrap_or(false)
            && !lock.contains(&k)
            && i.get("CbufSlot") == Some(0)
            && matches!(i.get("CbufOffset"), Some(o) if o == SLOT_BASE || o == SLOT_BASE + 1))
        .then_some(i)
    })
}

/// Whether a reached instruction reads `SR_ORDERING_TICKET` or
/// `SR_AFFINITY`, the start of every lock.
pub fn uses_ordering_registers(code: &[u8], f: &Flow) -> bool {
    insts(code).iter().enumerate().any(|(k, i)| {
        f.reached.get(k).copied().unwrap_or(false)
            && i.is_some_and(|i| {
                i.op() == Op::S2r && matches!(i.get("SReg"), Some(SR_ORDERING_TURN | SR_AFFINITY))
            })
    })
}

fn insts(code: &[u8]) -> Vec<Option<Inst>> {
    slots(code).map(|s| Inst::decode(s.word, s.at)).collect()
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
enum Loc {
    R(u8),
    P(u8),
    Cc,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Role {
    Turn,
    Affinity,
    Slot0,
    StepMasked,
    Step,
    Wanted,
    Slot,
    AddrLo,
    AddrHi,
    AddrCarry,
    Kill,
    NotKill,
    Lane,
    Live,
    Helper,
    Ballot,
    Active,
    Leader,
    ActiveLeader,
    Count,
    Elected,
    ActiveElected,
    Word,
    WordHigh,
    Reached,
    MulLo,
    MulMerge,
    Amount,
}

#[derive(Clone, Default)]
struct Roles {
    of: BTreeMap<Loc, Role>,
    written: BTreeSet<Loc>,
}

impl Roles {
    fn get(&self, l: Loc) -> Option<Role> {
        self.of.get(&l).copied()
    }

    fn reg(&self, i: &Inst, field: &str) -> Option<Role> {
        let r = i.get(field)?;
        if r >= RZ {
            return None;
        }
        self.get(Loc::R(r as u8))
    }

    fn set(&mut self, l: Loc, r: Role) {
        self.of.insert(l, r);
        self.written.insert(l);
    }

    fn set_reg(&mut self, i: &Inst, r: Role) -> Result<(), Why> {
        let d = i.get("Dest").ok_or(LOCK_SHAPE)?;
        if d >= RZ {
            return Err(LOCK_SHAPE);
        }
        self.set(Loc::R(d as u8), r);
        Ok(())
    }

    fn set_pred(&mut self, p: u64, r: Role) -> Result<(), Why> {
        if p >= PT {
            return Err(LOCK_SHAPE);
        }
        self.set(Loc::P(p as u8), r);
        Ok(())
    }

    fn clobber(&mut self, l: Loc) {
        self.of.remove(&l);
    }

    fn addr(&self, i: &Inst, field: &str) -> bool {
        i.get(field).is_some_and(|a| {
            a < RZ - 1
                && self.get(Loc::R(a as u8)) == Some(Role::AddrLo)
                && self.get(Loc::R(a as u8 + 1)) == Some(Role::AddrHi)
        })
    }
}

const LOCK_SHAPE: Why = "SR_ORDERING_TICKET lock: an instruction outside the recognised shape";

/// Whether every field of `i` other than `free` holds 0, except the ones
/// `want` names, which hold their value; the guard must be PT.
fn exactly(i: &Inst, want: &[(&str, u64)], free: &[&str]) -> bool {
    i.form().fields().iter().all(|f| {
        let v = f.get(i.word);
        if free.contains(&f.name) {
            return true;
        }
        if f.name == "Pred" {
            return v == want.iter().find(|w| w.0 == "Pred").map_or(PT, |w| w.1);
        }
        match want.iter().find(|w| w.0 == f.name) {
            Some(w) => v == w.1,
            None => v == 0,
        }
    })
}

fn unguarded_ret(i: &Inst) -> bool {
    i.op() == Op::Ret && exactly(i, &[("Ccc", CC_T)], &[])
}

fn guarded_ret(i: &Inst) -> Option<(u64, bool)> {
    let (p, inv) = i.guard()?;
    (i.op() == Op::Ret
        && u64::from(p) != PT
        && exactly(
            i,
            &[
                ("Ccc", CC_T),
                ("Pred", u64::from(p)),
                ("PredInv", u64::from(inv)),
            ],
            &[],
        ))
    .then_some((u64::from(p), inv))
}

fn isetp_u32(i: &Inst, cmp: u64) -> bool {
    i.op() == Op::Isetp
        && i.enc.src == Src::Reg
        && exactly(
            i,
            &[("IComp", cmp), ("SrcPred", PT), ("DestPredInv", PT)],
            &["SrcA", "SrcB", "DestPred"],
        )
}

/// One straight-line lock instruction applied to the roles.
fn step(r: &mut Roles, i: &Inst) -> Result<(), Why> {
    use Role::*;
    let regs = |r: &Roles, a: &str, b: &str| (r.reg(i, a), r.reg(i, b));
    match (i.op(), i.enc.src) {
        (Op::S2r, _) if exactly(i, &[("SReg", i.get("SReg").unwrap_or(0))], &["Dest"]) => {
            let role = match i.get("SReg") {
                Some(SR_ORDERING_TURN) => Turn,
                Some(SR_AFFINITY) => Affinity,
                Some(SR_KILL) => Kill,
                Some(SR_LANE) => Lane,
                _ => return Err(LOCK_SHAPE),
            };
            r.set_reg(i, role)
        }
        (Op::Lop, Src::Imm32) if r.reg(i, "SrcA") == Some(Turn) => {
            let role = match i.get("Imm32") {
                Some(0xff) => Slot0,
                Some(0xfe00) => StepMasked,
                _ => {
                    return Err(
                        "SR_ORDERING_TICKET lock: the ticket masked other than 0xff, 0xfe00",
                    );
                }
            };
            if !exactly(
                i,
                &[("Imm32", i.get("Imm32").unwrap_or(0))],
                &["Dest", "SrcA"],
            ) {
                return Err(LOCK_SHAPE);
            }
            r.set_reg(i, role)
        }
        (Op::Shr, Src::Imm)
            if exactly(
                i,
                &[("Imm20", 16), ("M", i.get("M").unwrap_or(0))],
                &["Dest", "SrcA"],
            ) =>
        {
            let role = match r.reg(i, "SrcA") {
                Some(Turn) => Wanted,
                Some(Word) => WordHigh,
                _ => return Err(LOCK_SHAPE),
            };
            r.set_reg(i, role)
        }
        (Op::Bfi, Src::Imm)
            if exactly(i, &[("Imm20", 0x808)], &["Dest", "SrcA", "SrcC"])
                && regs(r, "SrcA", "SrcC") == (Some(Affinity), Some(Slot0)) =>
        {
            r.set_reg(i, Slot)
        }
        (Op::Iadd, Src::Imm32)
            if exactly(i, &[("Imm32", 0x200)], &["Dest", "SrcA"])
                && r.reg(i, "SrcA") == Some(StepMasked) =>
        {
            r.set_reg(i, Step)
        }
        (Op::Iscadd, Src::CBuf)
            if exactly(
                i,
                &[("CbufOffset", SLOT_BASE), ("Imm5", 2), ("WriteCC", 1)],
                &["Dest", "SrcA"],
            ) && r.reg(i, "SrcA") == Some(Slot) =>
        {
            r.set_reg(i, AddrLo)?;
            r.set(Loc::Cc, AddrCarry);
            Ok(())
        }
        (Op::Iadd, Src::CBuf)
            if exactly(
                i,
                &[("SrcA", RZ), ("CbufOffset", SLOT_BASE + 1), ("X", 1)],
                &["Dest"],
            ) && r.get(Loc::Cc) == Some(AddrCarry) =>
        {
            r.set_reg(i, AddrHi)
        }
        (Op::Lop, Src::Reg)
            if exactly(
                i,
                &[("SrcA", RZ), ("DestPred", PT), ("Lop", 3), ("NegB", 1)],
                &["Dest", "SrcB"],
            ) && r.reg(i, "SrcB") == Some(Kill) =>
        {
            r.set_reg(i, NotKill)
        }
        (Op::Isetp, Src::Reg) if isetp_u32(i, 5) && i.get("SrcB") == Some(RZ) => {
            let role = match r.reg(i, "SrcA") {
                Some(NotKill) => Live,
                Some(Kill) => Helper,
                _ => return Err(LOCK_SHAPE),
            };
            r.set_pred(i.get("DestPred").unwrap_or(PT), role)
        }
        (Op::Isetp, Src::Reg) if isetp_u32(i, 2) => {
            let pair = regs(r, "SrcA", "SrcB");
            let role = match pair {
                (Some(Leader), Some(Lane)) | (Some(Lane), Some(Leader)) => Elected,
                (Some(ActiveLeader), Some(Lane)) | (Some(Lane), Some(ActiveLeader)) => {
                    ActiveElected
                }
                (Some(WordHigh), Some(Wanted)) | (Some(Wanted), Some(WordHigh)) => Reached,
                _ => return Err("SR_ORDERING_TICKET lock: a compare of other values"),
            };
            r.set_pred(i.get("DestPred").unwrap_or(PT), role)
        }
        (Op::Vote, _) => {
            let src = i.get("SrcPred").unwrap_or(PT);
            let role = match i.get("VoteMode") {
                Some(1) if src < PT && r.get(Loc::P(src as u8)) == Some(Live) => Ballot,
                Some(0) if src == PT => Active,
                _ => return Err(LOCK_SHAPE),
            };
            if !exactly(
                i,
                &[
                    ("SrcPred", src),
                    ("VoteMode", i.get("VoteMode").unwrap_or(0)),
                    ("VpDest", PT),
                ],
                &["Dest"],
            ) {
                return Err(LOCK_SHAPE);
            }
            r.set_reg(i, role)
        }
        (Op::Flo, Src::Reg) if exactly(i, &[], &["Dest", "SrcB"]) => {
            let role = match r.reg(i, "SrcB") {
                Some(Ballot) => Leader,
                Some(Active) => ActiveLeader,
                _ => return Err(LOCK_SHAPE),
            };
            r.set_reg(i, role)
        }
        (Op::Popc, Src::Reg)
            if exactly(i, &[], &["Dest", "SrcB"]) && r.reg(i, "SrcB") == Some(Active) =>
        {
            r.set_reg(i, Count)
        }
        (Op::Ldg, _)
            if exactly(
                i,
                &[("LsSize", 4), ("CacheOp", 1), ("E", 1)],
                &["Dest", "SrcA"],
            ) && r.addr(i, "SrcA") =>
        {
            r.set_reg(i, Word)
        }
        (Op::Xmad, Src::Reg) => {
            let srcs = (r.reg(i, "SrcA"), r.reg(i, "SrcB"));
            let role = if exactly(i, &[("SrcC", RZ)], &["Dest", "SrcA", "SrcB"])
                && srcs == (Some(Step), Some(Count))
            {
                MulLo
            } else if exactly(
                i,
                &[("SrcC", RZ), ("Mrg", 1), ("HiloB", 1)],
                &["Dest", "SrcA", "SrcB"],
            ) && srcs == (Some(Step), Some(Count))
            {
                MulMerge
            } else if exactly(
                i,
                &[("HiloA", 1), ("HiloB", 1), ("Psl", 1), ("XmadCop", 4)],
                &["Dest", "SrcA", "SrcB", "SrcC"],
            ) && srcs == (Some(Step), Some(MulMerge))
                && r.reg(i, "SrcC") == Some(MulLo)
            {
                Amount
            } else {
                return Err(
                    "SR_ORDERING_TICKET lock: a release amount other than step times count",
                );
            };
            r.set_reg(i, role)
        }
        _ => Err(LOCK_SHAPE),
    }
}

/// The instructions from `k` through the first unguarded `RET`, at most
/// 24.
fn body(insts: &[Option<Inst>], k: usize) -> Result<Vec<(usize, Inst)>, Why> {
    let mut out = Vec::new();
    for (j, i) in insts.iter().enumerate().skip(k).take(24) {
        let i = i.ok_or(LOCK_SHAPE)?;
        out.push((j, i));
        if unguarded_ret(&i) {
            return Ok(out);
        }
    }
    Err("SR_ORDERING_TICKET lock: a lock subroutine without its return")
}

fn call_target(i: &Inst) -> Option<usize> {
    (i.op() == Op::Cal && exactly(i, &[("Inc", 1)], &["Imm24"]))
        .then(|| branch_target(i.at, i.word))
        .flatten()
}

/// Runs the elect subroutine called at `site`: its instructions, and the
/// predicate that holds whether this lane is elected.
fn elect(
    insts: &[Option<Inst>],
    site: usize,
    r: &mut Roles,
    lock: &mut BTreeSet<usize>,
) -> Result<u64, Why> {
    let e = insts[site]
        .as_ref()
        .and_then(call_target)
        .ok_or("SR_ORDERING_TICKET lock: wait or release without the lane election")?;
    let b = body(insts, e)?;
    for (j, i) in &b[..b.len() - 1] {
        lock.insert(*j);
        step(r, i)?;
    }
    lock.insert(b[b.len() - 1].0);
    let p =
        r.of.iter()
            .find(|(l, role)| matches!(l, Loc::P(_)) && **role == Role::Elected)
            .map(|(l, _)| match l {
                Loc::P(p) => u64::from(*p),
                _ => PT,
            })
            .ok_or("SR_ORDERING_TICKET lock: the election elects no lane")?;
    let ret = insts
        .get(site + 1)
        .copied()
        .flatten()
        .as_ref()
        .and_then(guarded_ret);
    if ret != Some((p, true)) {
        return Err("SR_ORDERING_TICKET lock: a lane other than the elected one goes on");
    }
    Ok(p)
}

fn wait(
    insts: &[Option<Inst>],
    w: usize,
    r: &mut Roles,
    lock: &mut BTreeSet<usize>,
) -> Result<(), Why> {
    elect(insts, w, r, lock)?;
    let at = |k: usize| insts.get(w + k).copied().flatten().ok_or(LOCK_SHAPE);
    lock.extend(w..w + 11);
    let mut pq = None;
    for first in [2, 6] {
        for k in first..first + 3 {
            step(r, &at(k)?)?;
        }
        let p =
            r.of.iter()
                .find(|(l, role)| matches!(l, Loc::P(_)) && **role == Role::Reached)
                .map(|(l, _)| *l)
                .ok_or(LOCK_SHAPE)?;
        let Loc::P(p) = p else { return Err(LOCK_SHAPE) };
        let isetp = at(first + 2)?;
        if isetp.get("DestPred") != Some(u64::from(p)) {
            return Err(LOCK_SHAPE);
        }
        pq = Some(u64::from(p));
        r.clobber(Loc::P(p));
    }
    let p = pq.ok_or(LOCK_SHAPE)?;
    if guarded_ret(&at(5)?) != Some((p, false)) {
        return Err("SR_ORDERING_TICKET lock: the wait does not return once the count is reached");
    }
    let bra = at(9)?;
    if bra.op() != Op::Bra
        || !exactly(
            &bra,
            &[("Ccc", CC_T), ("Pred", p), ("PredInv", 1)],
            &["Imm24"],
        )
        || branch_target(bra.at, bra.word) != Some(w + 6)
    {
        return Err(
            "SR_ORDERING_TICKET lock: the wait does not load again until the count is reached",
        );
    }
    for (k, j) in [(2, 6), (3, 7), (4, 8)] {
        if at(k)?.word != at(j)?.word {
            return Err("SR_ORDERING_TICKET lock: the wait's loop differs from its first test");
        }
    }
    if !unguarded_ret(&at(10)?) {
        return Err(LOCK_SHAPE);
    }
    Ok(())
}

fn release(
    insts: &[Option<Inst>],
    rel: usize,
    r: &mut Roles,
    lock: &mut BTreeSet<usize>,
) -> Result<(), Why> {
    elect(insts, rel, r, lock)?;
    let b = body(insts, rel + 2)?;
    lock.extend(rel..rel + 2);
    let (mut helpers_out, mut fenced, mut added) = (false, false, false);
    for (j, i) in &b[..b.len() - 1] {
        lock.insert(*j);
        if added {
            return Err("SR_ORDERING_TICKET lock: the release does more after its add");
        }
        if let Some((p, inv)) = guarded_ret(i) {
            if helpers_out || inv || r.get(Loc::P(p as u8)) != Some(Role::Helper) {
                return Err("SR_ORDERING_TICKET lock: the release returns other than for helpers");
            }
            helpers_out = true;
            continue;
        }
        if i.op() == Op::Membar {
            if !exactly(i, &[("Membar", 3)], &[]) {
                return Err("SR_ORDERING_TICKET lock: a release barrier other than MEMBAR.VC");
            }
            fenced = true;
            continue;
        }
        if i.op() == Op::Red {
            let (p, inv) = i.guard().unwrap_or((7, false));
            if inv
                || p == 7
                || r.get(Loc::P(p)) != Some(Role::ActiveElected)
                || !exactly(i, &[("E", 1), ("Pred", u64::from(p))], &["SrcA", "SrcB"])
                || !r.addr(i, "SrcA")
                || r.reg(i, "SrcB") != Some(Role::Amount)
            {
                return Err("SR_ORDERING_TICKET lock: a release add other than the elected lane's");
            }
            if !(fenced && helpers_out) {
                return Err("SR_ORDERING_TICKET lock: the release adds before its barrier");
            }
            added = true;
            continue;
        }
        if i.op() == Op::Vote && !helpers_out {
            return Err("SR_ORDERING_TICKET lock: the release counts helper lanes");
        }
        step(r, i)?;
    }
    lock.insert(b[b.len() - 1].0);
    if !added {
        return Err("SR_ORDERING_TICKET lock: a release without its add");
    }
    Ok(())
}

type Guard = Option<(u8, bool)>;

/// What a program instruction reads, certainly writes and may write.
struct Fx {
    reads: Vec<Loc>,
    kills: Vec<Loc>,
    writes: Vec<Loc>,
}

fn regs(v: Option<u64>, n: u64) -> Vec<Loc> {
    match v {
        Some(v) if v < RZ => (v..(v + n).min(RZ)).map(|r| Loc::R(r as u8)).collect(),
        _ => Vec::new(),
    }
}

fn dim_regs(i: &Inst) -> u64 {
    match i.get("Dim") {
        Some(0 | 1) => 1,
        Some(2 | 3) => 2,
        Some(4 | 5) => 3,
        _ => 4,
    }
}

fn size_regs(v: Option<u64>) -> Option<u64> {
    match v? {
        0..=4 => Some(1),
        5 => Some(2),
        6 | 7 => Some(4),
        _ => None,
    }
}

fn fx(i: &Inst, outputs: &[u8]) -> Fx {
    let get = |n: &str| i.get(n);
    let mut reads = Vec::new();
    let mut writes = Vec::new();
    let mut exact = true;
    let wide = u64::from(get("E") == Some(1)) + 1;
    match i.op() {
        Op::Mov
        | Op::Iadd
        | Op::Iadd3
        | Op::Iscadd
        | Op::Lop
        | Op::Lop3
        | Op::Shr
        | Op::Shl
        | Op::Xmad
        | Op::Imad
        | Op::Bfe
        | Op::Bfi
        | Op::Ffma
        | Op::Fadd
        | Op::Fmul
        | Op::Fmnmx
        | Op::Imnmx
        | Op::Mufu
        | Op::Fset
        | Op::Iset
        | Op::Sel
        | Op::Popc
        | Op::Flo
        | Op::Prmt
        | Op::Fcmp
        | Op::Icmp
        | Op::S2r
        | Op::Ipa => {
            for s in ["SrcA", "SrcB", "SrcC"] {
                reads.extend(regs(get(s), 1));
            }
            writes.extend(regs(get("Dest"), 1));
        }
        Op::F2i | Op::I2f | Op::F2f | Op::I2i => {
            let wide_src = matches!(i.op(), Op::F2i | Op::F2f) && get("SrcFmt") == Some(3)
                || i.op() == Op::I2f && matches!(get("ISrcFmt"), Some(3 | 7));
            let wide_dest = matches!(i.op(), Op::F2i) && matches!(get("IDstFmt"), Some(3 | 7))
                || matches!(i.op(), Op::I2f | Op::F2f) && get("DstFmt") == Some(3);
            reads.extend(regs(get("SrcB"), 1 + u64::from(wide_src)));
            writes.extend(regs(get("Dest"), 1 + u64::from(wide_dest)));
        }
        Op::Isetp | Op::Fsetp | Op::Psetp => {
            for s in ["SrcA", "SrcB", "SrcC"] {
                reads.extend(regs(get(s), 1));
            }
        }
        Op::Ldg | Op::Ld => {
            reads.extend(regs(get("SrcA"), wide));
            match size_regs(get("LsSize")) {
                Some(n) => writes.extend(regs(get("Dest"), n)),
                None => {
                    writes.extend(regs(get("Dest"), 4));
                    exact = false;
                }
            }
        }
        Op::Stg | Op::St => {
            reads.extend(regs(get("SrcA"), wide));
            reads.extend(regs(get("Dest"), size_regs(get("LsSize")).unwrap_or(4)));
        }
        Op::SuldDB => {
            reads.extend(regs(get("SrcA"), dim_regs(i)));
            reads.extend(regs(get("SrcC"), 1));
            match size_regs(get("Size")) {
                Some(n) => writes.extend(regs(get("Dest"), n)),
                None => {
                    writes.extend(regs(get("Dest"), 4));
                    exact = false;
                }
            }
        }
        Op::SustB => {
            reads.extend(regs(get("SrcA"), dim_regs(i)));
            reads.extend(regs(get("SrcC"), 1));
            reads.extend(regs(get("Dest"), 4));
        }
        Op::Exit => reads.extend(outputs.iter().map(|&r| Loc::R(r))),
        Op::Ssy | Op::Sync | Op::Bra | Op::Nop | Op::Depbar | Op::Kil => {}
        Op::Texs | Op::Tlds | Op::Tld4s => {
            let sources = match (i.op(), get("Target")) {
                (Op::Texs, Some(0)) | (Op::Tlds, Some(0)) => 1,
                (Op::Texs, Some(1 | 2)) | (Op::Tlds, Some(1 | 2)) => 2,
                _ => 4,
            };
            if sources == 4 {
                reads.extend(regs(get("SrcA"), 2));
                reads.extend(regs(get("SrcB"), 2));
            } else {
                reads.extend(regs(get("SrcA"), 1));
                if sources == 2 {
                    reads.extend(regs(get("SrcB"), 1));
                }
            }
            let rd2 = get("Dest2").unwrap_or(RZ);
            let w = if i.op() == Op::Tld4s {
                4
            } else {
                get("WMask").unwrap_or(0) as usize & 7
            };
            let n = u64::from(super::build::TEXS_MASKS[usize::from(rd2 != RZ)][w].count_ones());
            writes.extend(regs(get("Dest"), n.min(2)));
            writes.extend(regs(Some(rd2), n.saturating_sub(2)));
        }
        _ => {
            exact = false;
            for f in i.form().fields() {
                let v = f.get(i.word);
                if f.name.starts_with("Src")
                    || f.name.starts_with("Tex")
                    || f.name.starts_with("Dest")
                {
                    reads.extend(regs(Some(v), 4));
                }
                if f.name.starts_with("Dest") && !f.name.contains("Pred") {
                    writes.extend(regs(Some(v), 4));
                }
            }
            writes.extend((0..7).map(Loc::P));
            writes.push(Loc::Cc);
        }
    }
    let guard = i.guard().filter(|g| *g != (7, false));
    if let Some((p, _)) = guard {
        reads.push(Loc::P(p));
    }
    for f in i.form().fields() {
        let v = f.get(i.word);
        let n = f.name;
        if n.contains("Pred")
            && !n.starts_with("Dest")
            && !n.ends_with("Inv")
            && n != "Pred"
            && v < PT
        {
            reads.push(Loc::P(v as u8));
        }
    }
    if i.op() == Op::P2r {
        reads.extend((0..7).map(Loc::P));
    }
    if get("X") == Some(1) || get("Ccc").is_some_and(|c| c != CC_T) {
        reads.push(Loc::Cc);
    }
    let mut pred_writes = Vec::new();
    match i.op() {
        Op::Isetp | Op::Fsetp | Op::Psetp | Op::Dsetp | Op::Hsetp2 | Op::Csetp | Op::Vsetp => {
            for n in ["DestPred", "DestPredInv"] {
                pred_writes.extend(get(n).filter(|&p| p < PT).map(|p| Loc::P(p as u8)));
            }
        }
        Op::Lop | Op::Lop3 => {
            pred_writes.extend(get("DestPred").filter(|&p| p < PT).map(|p| Loc::P(p as u8)));
        }
        Op::Vote => pred_writes.extend(get("VpDest").filter(|&p| p < PT).map(|p| Loc::P(p as u8))),
        _ => {}
    }
    if let Some(p) = get("DestPred2").filter(|&p| p < PT) {
        writes.push(Loc::P(p as u8));
    }
    if i.op() == Op::R2p {
        writes.extend((0..7).map(Loc::P));
    }
    let cc = get("WriteCC") == Some(1);
    let mut kills = Vec::new();
    if guard.is_none() {
        if exact {
            kills.extend(writes.iter().copied().filter(|l| matches!(l, Loc::R(_))));
        }
        kills.extend(pred_writes.iter().copied());
        if cc {
            kills.push(Loc::Cc);
        }
    }
    writes.extend(pred_writes);
    if cc {
        writes.push(Loc::Cc);
    }
    Fx {
        reads,
        kills,
        writes,
    }
}

/// The program's own instructions: every reached one outside the lock,
/// with a call of the lock going on to the instruction after it.
struct Main {
    succ: BTreeMap<usize, BTreeSet<usize>>,
}

impl Main {
    fn reach(&self, from: usize, stop: &[usize]) -> BTreeSet<usize> {
        let mut seen = BTreeSet::new();
        let mut work = vec![from];
        while let Some(k) = work.pop() {
            if !seen.insert(k) || stop.contains(&k) {
                continue;
            }
            work.extend(self.succ.get(&k).into_iter().flatten().copied());
        }
        seen
    }
}

/// Live locations before each instruction of `m`: a location read under a
/// guard stays live through a write under the same guard only until that
/// write, which a later read under the guard sees.
fn live(m: &Main, fxs: &BTreeMap<usize, (Fx, Guard)>) -> BTreeMap<usize, BTreeSet<(Loc, Guard)>> {
    let mut live_in: BTreeMap<usize, BTreeSet<(Loc, Guard)>> = BTreeMap::new();
    loop {
        let mut changed = false;
        for (&k, (fx, guard)) in fxs.iter().rev() {
            let mut out: BTreeSet<(Loc, Guard)> = BTreeSet::new();
            for s in m.succ.get(&k).into_iter().flatten() {
                out.extend(live_in.get(s).into_iter().flatten().copied());
            }
            let mut inn: BTreeSet<(Loc, Guard)> = BTreeSet::new();
            for (l, g) in out {
                if guard.is_none() && fx.kills.contains(&l) {
                    continue;
                }
                if guard.is_some() && g == *guard && fx.writes.contains(&l) {
                    continue;
                }
                let g = match g {
                    Some((p, _)) if fx.writes.contains(&Loc::P(p)) => None,
                    g => g,
                };
                inn.insert((l, g));
            }
            for &l in &fx.reads {
                inn.insert((l, *guard));
            }
            if live_in.get(&k) != Some(&inn) {
                live_in.insert(k, inn);
                changed = true;
            }
        }
        if !changed {
            return live_in;
        }
    }
}

/// The registers the fragment epilogue reads, as the translator's
/// `output_registers`: the enabled components of each color target the
/// SPH enables (four registers apart), then the sample mask and depth.
fn outputs(p: &Program) -> Vec<u8> {
    let Some(s) = &p.sph else { return Vec::new() };
    let (targets, flags) = (s.words[18], s.words[19]);
    let mut out = Vec::new();
    let mut reg = 0u8;
    for t in 0..8 {
        let mask = (targets >> (4 * t)) & 0xf;
        if mask == 0 {
            continue;
        }
        out.extend((0..4u8).filter(|c| mask >> c & 1 == 1).map(|c| reg + c));
        reg += 4;
    }
    if flags & 1 != 0 {
        out.push(reg);
    }
    if flags & 2 != 0 {
        out.push(reg + 1);
    }
    out
}

/// The lock of `p` whose control flow `f` describes, or why its ticket
/// reads are not one.
///
/// # Errors
///
/// The first part of the shape the program does not have.
pub fn plan(p: &Program, f: &Flow) -> Result<Plan, Why> {
    if p.stage() != Stage::Fragment {
        return Err("SR_ORDERING_TICKET lock outside a fragment program");
    }
    if f.dispatch {
        return Err("SR_ORDERING_TICKET lock in a program dispatched at run time");
    }
    let insts = insts(&p.code);
    let reached = |k: usize| f.reached.get(k).copied().unwrap_or(false);
    let ordering_reads: Vec<usize> = (0..insts.len())
        .filter(|&k| {
            reached(k)
                && insts[k].is_some_and(|i| {
                    i.op() == Op::S2r
                        && matches!(i.get("SReg"), Some(SR_ORDERING_TURN | SR_AFFINITY))
                })
        })
        .collect();
    if ordering_reads.len() != 2 {
        return Err("SR_ORDERING_TICKET lock: other than one ticket and one affinity read");
    }
    let mut calls: Vec<(usize, usize)> = f.calls.iter().map(|(&k, &t)| (k, t)).collect();
    calls.sort();
    let setup_entry = (0..=ordering_reads[0])
        .rev()
        .find(|&e| calls.iter().any(|c| c.1 == e))
        .ok_or("SR_ORDERING_TICKET lock: the ticket is not read in a subroutine")?;
    let setup_sites: Vec<usize> = calls
        .iter()
        .filter(|c| c.1 == setup_entry)
        .map(|c| c.0)
        .collect();
    let [s0] = setup_sites[..] else {
        return Err("SR_ORDERING_TICKET lock: the setup is called other than once");
    };
    let mut r = Roles::default();
    let mut lock = BTreeSet::new();
    let sb = body(&insts, setup_entry)?;
    for (j, i) in &sb[..sb.len() - 1] {
        lock.insert(*j);
        step(&mut r, i)?;
    }
    lock.insert(sb[sb.len() - 1].0);
    if !ordering_reads.iter().all(|t| lock.contains(t)) {
        return Err("SR_ORDERING_TICKET lock: the affinity is read outside the setup");
    }
    let setup_writes = r.written.clone();
    let (mut waits, mut releases) = (Vec::new(), Vec::new());
    for &(site, t) in &calls {
        if site == s0 || lock.contains(&site) {
            continue;
        }
        let head = insts.get(t).copied().flatten();
        if head.is_some_and(|i| i.op() != Op::Cal) {
            continue;
        }
        match insts.get(t + 2).copied().flatten().map(|i| i.op()) {
            Some(Op::Ldg) => waits.push(site),
            Some(Op::S2r) => releases.push(site),
            _ => return Err("SR_ORDERING_TICKET lock: a call other than setup, wait and release"),
        }
    }
    let ([w0], [r0]) = (&waits[..], &releases[..]) else {
        return Err("SR_ORDERING_TICKET lock: other than one wait and one release");
    };
    let (w0, r0) = (*w0, *r0);
    let (wt, rt) = (f.calls[&w0], f.calls[&r0]);
    let mut lw = BTreeSet::new();
    wait(&insts, wt, &mut r.clone(), &mut lw)?;
    let mut rl = BTreeSet::new();
    release(&insts, rt, &mut r.clone(), &mut rl)?;
    let lock_all: BTreeSet<usize> = lock.iter().chain(&lw).chain(&rl).copied().collect();
    let main_nodes: BTreeSet<usize> = (0..insts.len())
        .filter(|&k| reached(k) && !lock_all.contains(&k))
        .collect();
    let mut main_succ: BTreeMap<usize, BTreeSet<usize>> = BTreeMap::new();
    for &k in &main_nodes {
        let s = f.succ.get(&k).cloned().unwrap_or_default();
        let want = if k == s0 {
            Some(setup_entry)
        } else if k == w0 {
            Some(wt)
        } else if k == r0 {
            Some(rt)
        } else {
            None
        };
        let into: BTreeSet<usize> = s.intersection(&lock_all).copied().collect();
        match want {
            Some(t) if into == BTreeSet::from([t]) && s.len() == 1 => {
                main_succ.insert(k, BTreeSet::from([k + 1]));
            }
            None if into.is_empty() => {
                let i = insts[k].ok_or(LOCK_SHAPE)?;
                if matches!(
                    i.op(),
                    Op::Cal | Op::Jcal | Op::Ret | Op::Pret | Op::Brx | Op::Jmx
                ) {
                    return Err("SR_ORDERING_TICKET lock: the program has other calls");
                }
                if i.get("CbufSlot") == Some(0)
                    && matches!(i.get("CbufOffset"), Some(o) if o == SLOT_BASE || o == SLOT_BASE + 1)
                {
                    return Err("SR_ORDERING_TICKET lock: the program reads the slot base");
                }
                if i.op() == Op::Ldc {
                    return Err("SR_ORDERING_TICKET lock: the program reads constants by address");
                }
                main_succ.insert(k, s);
            }
            _ => {
                return Err(
                    "SR_ORDERING_TICKET lock: the program enters the lock other than by its calls",
                );
            }
        }
    }
    for &k in &lock_all {
        let s = f.succ.get(&k).cloned().unwrap_or_default();
        for t in s {
            if !lock_all.contains(&t) && ![s0 + 1, w0 + 1, r0 + 1].contains(&t) {
                return Err(
                    "SR_ORDERING_TICKET lock: the lock goes elsewhere than back to its caller",
                );
            }
        }
    }
    let rets = |entry_body: &[usize], want: usize| {
        entry_body.iter().all(|k| {
            let s = f.succ.get(k).cloned().unwrap_or_default();
            s.iter().all(|t| lock_all.contains(t) || *t == want)
        })
    };
    let sbody: Vec<usize> = sb.iter().map(|x| x.0).collect();
    let wbody: Vec<usize> = (wt..wt + 11).collect();
    let rbody: Vec<usize> = (rt..rt + 2)
        .chain(body(&insts, rt + 2)?.iter().map(|x| x.0))
        .collect();
    if !rets(&sbody, s0 + 1) || !rets(&wbody, w0 + 1) || !rets(&rbody, r0 + 1) {
        return Err("SR_ORDERING_TICKET lock: a lock subroutine called from more than one place");
    }
    let m = Main { succ: main_succ };
    let mut fxs: BTreeMap<usize, (Fx, Guard)> = main_nodes
        .iter()
        .map(|&k| {
            let i = insts[k].expect("decoded");
            let g = i.guard().filter(|g| *g != (7, false));
            let fx = if [s0, w0, r0].contains(&k) {
                Fx {
                    reads: Vec::new(),
                    kills: Vec::new(),
                    writes: Vec::new(),
                }
            } else {
                fx(&i, &outputs(p))
            };
            (k, (fx, g))
        })
        .collect();
    let ends: BTreeSet<usize> = main_nodes
        .iter()
        .copied()
        .filter(|k| {
            m.succ.get(k).is_none_or(BTreeSet::is_empty)
                || insts[*k].is_some_and(|i| matches!(i.op(), Op::Exit | Op::Kil))
        })
        .collect();
    let hits = |from: usize, stop: &[usize], bad: &[usize]| {
        let seen = m.reach(from, stop);
        bad.iter().any(|b| seen.contains(b))
            || seen.iter().any(|k| ends.contains(k) && !stop.contains(k))
    };
    if hits(0, &[s0], &[w0, r0])
        || hits(s0 + 1, &[w0], &[s0, r0])
        || hits(w0 + 1, &[r0], &[s0, w0])
        || m.reach(r0 + 1, &[])
            .iter()
            .any(|k| [s0, w0, r0].contains(k))
        || !m.reach(0, &[]).contains(&r0)
    {
        return Err(
            "SR_ORDERING_TICKET lock: setup, wait and release not once each in order on every path",
        );
    }
    for (&k, &(_, t)) in &f.pushes {
        let i = insts[k].ok_or(LOCK_SHAPE)?;
        if main_nodes.contains(&k)
            && !matches!(i.op(), Op::Cal | Op::Jcal)
            && [w0, r0].iter().any(|&c| k < c && c < t)
        {
            return Err("SR_ORDERING_TICKET lock: the wait or release inside a divergent region");
        }
    }
    for &k in &main_nodes {
        let i = insts[k].ok_or(LOCK_SHAPE)?;
        if !matches!(i.op(), Op::Bra | Op::Sync | Op::Brk | Op::Cont) {
            continue;
        }
        for &t in f.succ.get(&k).into_iter().flatten() {
            let (lo, hi) = (k.min(t), k.max(t));
            if t != k + 1 && [w0, r0].iter().any(|&c| lo < c && c < hi) {
                return Err("SR_ORDERING_TICKET lock: a branch across the wait or release");
            }
        }
    }
    let clobber = |r: &mut Roles, from: usize, stop: usize| {
        for k in m.reach(from, &[stop]) {
            if k == stop {
                continue;
            }
            for l in &fxs[&k].0.writes {
                r.clobber(*l);
            }
        }
    };
    let mut roles = r.clone();
    clobber(&mut roles, s0 + 1, w0);
    roles.written.clear();
    wait(&insts, wt, &mut roles, &mut BTreeSet::new())?;
    let wait_writes = roles.written.clone();
    clobber(&mut roles, w0 + 1, r0);
    roles.written.clear();
    release(&insts, rt, &mut roles, &mut BTreeSet::new())?;
    let release_writes = roles.written.clone();
    for (site, written) in [
        (s0, &setup_writes),
        (w0, &wait_writes),
        (r0, &release_writes),
    ] {
        let all: Vec<Loc> = written.iter().copied().collect();
        fxs.insert(
            site,
            (
                Fx {
                    reads: Vec::new(),
                    kills: all.clone(),
                    writes: all,
                },
                None,
            ),
        );
    }
    let lv = live(&m, &fxs);
    for (site, written) in [
        (s0, &setup_writes),
        (w0, &wait_writes),
        (r0, &release_writes),
    ] {
        let after = lv.get(&(site + 1)).cloned().unwrap_or_default();
        if after.iter().any(|(l, _)| written.contains(l)) {
            return Err("SR_ORDERING_TICKET lock: the program reads a value the lock wrote");
        }
    }
    Ok(Plan {
        setup: s0,
        wait: w0,
        release: r0,
    })
}

/// `code` with the lock's three calls replaced by `NOP`, so that the lock
/// subroutines are no longer reached.
pub fn without_calls(code: &[u8], plan: &Plan) -> Vec<u8> {
    let mut out = code.to_vec();
    for k in [plan.setup, plan.wait, plan.release] {
        let at = super::flow::offset(k) as usize;
        out[at..at + 8].copy_from_slice(&NOP.to_le_bytes());
    }
    out
}

/// Maxwell `NOP` (envydis's `nop`), the guard PT and the test `T`.
const NOP: u64 = 0x50b0_0000_0007_0f00;
