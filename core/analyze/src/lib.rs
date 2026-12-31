//! Function boundaries, control flow, jump tables and indirect targets, generic over
//! a guest's CPU frontend.
//!
//! [`discover`] finds the functions of one [`Module`]: it starts from the
//! entries the guest names (entry point, symbols, unwind entries,
//! relocation-stored pointers), lifts each function's extent by
//! reachability over the IR's next-pc ([`extent`]), and adds direct call
//! targets and code addresses the code computes ([`consts`]) as new entries
//! until nothing new appears. Then every extent is lifted again against the
//! final entry set, so a jump to an entry found late becomes a tail call
//! rather than a copy of its code. Jump tables are resolved by running the
//! code before the jump ([`tables`]); their targets join the function. A
//! computed jump that is not a recognized table stays a dynamic exit through
//! the dispatcher. [`unresolved_transfers`] lists those dynamic exits and
//! the indirect calls, for coverage reports. [`rediscover`] lifts again only
//! the functions a change to the module's bytes touches.

mod binary;
mod consts;
pub mod escape;
mod incremental;
mod inline;
mod keeps;
mod memo;
mod ranges;
mod runs;
mod slots;
pub mod stack;
mod tables;
pub mod total;
pub mod trace;
mod transfers;

pub use binary::{FORMAT, from_bytes, to_bytes};
pub use incremental::{Reuse, rediscover, stale, touching};
pub use inline::{inline_body, inline_transfers};
pub use slots::{SlotUses, slot_uses};
pub use transfers::{
    Source, Transfer, TransferKind, transfer_slots, unique_imports, unresolved_transfers,
};

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::sync::Arc;

use relift_guest::{Frontend, LiftFailure, Module, RootKind};
use relift_ir::{Block, Flow, Next, Reg};

pub use runs::Runs;
pub use tables::continuations::{
    ContinuationStats, continuations, continuations_for, register_continuations,
    register_continuations_for,
};

/// Why analysis treats an address as a function entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum EntryKind {
    /// The guest named it.
    Root(RootKind),
    /// A direct call targets it.
    Called,
    /// The code computes it as a value (address taken).
    AddressTaken,
}

/// One lifted instruction, or why it could not be lifted.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Insn {
    /// The lifted block, one allocation shared by every function that
    /// holds the instruction.
    Lifted(Arc<Block>),
    /// The frontend refused it; the emitter reports it at run time.
    Failed(LiftFailure),
}

/// One function: an entry and every instruction reachable from it without
/// entering another function.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Function {
    /// The entry address.
    pub entry: u64,
    /// The symbol name, when the guest gave one.
    pub name: Option<String>,
    /// Why it is an entry (the first reason found, in [`EntryKind`] order).
    pub kind: EntryKind,
    /// The instructions by address.
    pub insts: BTreeMap<u64, Insn>,
    /// The targets of the jump tables, by the address of their computed jump.
    pub tables: BTreeMap<u64, Vec<u64>>,
    /// The landing pads of the module's unwind tables that serve a call in
    /// this function and lie in its extent.
    pub pads: BTreeSet<u64>,
}

impl Function {
    /// The guest bytes from the entry to the end of the last instruction,
    /// for crash mapping.
    pub fn span(&self, granule: u64) -> u64 {
        let last = self
            .insts
            .iter()
            .next_back()
            .map(|(pc, i)| match i {
                Insn::Lifted(b) => pc + u64::from(b.len),
                Insn::Failed(_) => pc + granule,
            })
            .unwrap_or(self.entry);
        last.saturating_sub(self.entry)
    }
}

/// The functions of one module.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Analysis {
    /// The functions by entry address.
    pub functions: BTreeMap<u64, Function>,
}

impl Analysis {
    /// Whether `addr` is a function entry.
    pub fn is_entry(&self, addr: u64) -> bool {
        self.functions.contains_key(&addr)
    }

    /// How many instructions failed to lift, over all functions (an
    /// instruction shared by several extents counts once per function).
    pub fn failures(&self) -> usize {
        self.functions
            .values()
            .flat_map(|f| f.insts.values())
            .filter(|i| matches!(i, Insn::Failed(_)))
            .count()
    }
}

/// A hasher for instruction addresses.
#[derive(Clone, Copy, Default)]
struct PcHasher(u64);

impl std::hash::Hasher for PcHasher {
    fn finish(&self) -> u64 {
        self.0
    }

    fn write(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.0 = (self.0.rotate_left(8) ^ u64::from(b)).wrapping_mul(0x9e37_79b9_7f4a_7c15);
        }
    }

    fn write_u64(&mut self, n: u64) {
        self.0 = (self.0 ^ n)
            .wrapping_mul(0x9e37_79b9_7f4a_7c15)
            .rotate_left(29);
    }
}

type PcHash = std::hash::BuildHasherDefault<PcHasher>;

/// Lifts and caches instructions by address, for a group of functions
/// that one thread explores or lifts one after another.
struct Lifter<'a> {
    fe: &'a dyn Frontend,
    module: &'a Module,
    cache: HashMap<u64, Insn, PcHash>,
    pads: &'a Pads,
    /// What each called function's code proves about the preserved
    /// registers ([`keeps`]), by entry.
    keeps: HashMap<u64, keeps::Proof, PcHash>,
    memo: Option<&'a memo::Memo>,
    trace: memo::Trace,
}

impl<'a> Lifter<'a> {
    fn new(fe: &'a dyn Frontend, module: &'a Module, pads: &'a Pads) -> Lifter<'a> {
        Lifter {
            fe,
            module,
            cache: HashMap::default(),
            pads,
            keeps: HashMap::default(),
            memo: None,
            trace: memo::Trace::default(),
        }
    }

    /// The preserved registers a call to `target` keeps: the frontend's
    /// preserved ones less those the callee's code proves it changes
    /// ([`keeps`]); `None` when `target` is not code of the module (an
    /// import, a computed target) or the frontend names no stack pointer,
    /// so the calling convention stands.
    fn kept_by(&mut self, target: u64) -> Option<Vec<Reg>> {
        let sp = self.fe.stack_pointer()?;
        if !self.module.is_code(target) {
            return None;
        }
        let regs: Vec<Reg> = self
            .fe
            .preserved()
            .into_iter()
            .filter(|&r| r != sp)
            .collect();
        let proof = self.code_keeps(target, &regs, keeps::DEPTH);
        let mut kept: Vec<Reg> = regs
            .into_iter()
            .filter(|r| !proof.clobbered.contains(r))
            .collect();
        kept.push(sp);
        Some(kept)
    }

    fn code_keeps(&mut self, target: u64, regs: &[Reg], depth: u32) -> keeps::Proof {
        self.trace.read(target, self.keeps.get(&target));
        if let Some(k) = self.keeps.get(&target) {
            return keeps::Proof {
                kept: k
                    .kept
                    .iter()
                    .copied()
                    .filter(|r| regs.contains(r))
                    .collect(),
                clobbered: k
                    .clobbered
                    .iter()
                    .copied()
                    .filter(|r| regs.contains(r))
                    .collect(),
            };
        }
        if !self.module.is_code(target) {
            return keeps::Proof::default();
        }
        let Some(sp) = self.fe.stack_pointer() else {
            return keeps::Proof::default();
        };
        let key = (target, depth);
        if let Some(result) = self
            .memo
            .and_then(|m| m.replay(key, regs, &self.keeps, &mut self.trace))
        {
            if depth == keeps::DEPTH {
                self.keeps.insert(target, result.clone());
            }
            return result;
        }
        let parent = std::mem::replace(&mut self.trace, memo::Trace::start());
        // A recursive call proves nothing about itself.
        self.keeps.insert(target, keeps::Proof::default());
        let fe = self.fe;
        let k = keeps::keeps(fe, self, target, regs, sp, depth);
        let trace = std::mem::replace(&mut self.trace, parent);
        if let Some(memo) = self.memo {
            memo.record(key, regs, &k, trace, &mut self.trace);
        }
        if depth == keeps::DEPTH {
            self.keeps.insert(target, k.clone());
        } else {
            self.keeps.remove(&target);
        }
        k
    }
}

impl keeps::Code for Lifter<'_> {
    fn block(&mut self, pc: u64) -> Option<Arc<Block>> {
        if !self.module.is_code(pc) {
            return None;
        }
        match self.get_with(pc, self.memo) {
            Insn::Lifted(b) => Some(b),
            Insn::Failed(_) => None,
        }
    }

    fn keeps(&mut self, target: u64, regs: &[Reg], depth: u32) -> keeps::Proof {
        self.code_keeps(target, regs, depth)
    }
}

impl Lifter<'_> {
    /// Drops the cached instructions below `next`, the entry explored
    /// next (all of them when there is none): code below an entry is
    /// rarely part of its extent.
    fn keep_from(&mut self, next: Option<u64>) {
        match next {
            Some(n) => self.cache.retain(|pc, _| *pc >= n),
            None => self.cache.clear(),
        }
    }

    fn get(&mut self, pc: u64) -> Insn {
        self.get_with(pc, None)
    }

    fn get_with(&mut self, pc: u64, memo: Option<&memo::Memo>) -> Insn {
        if let Some(i) = self.cache.get(&pc) {
            return i.clone();
        }
        let lift = || match self.fe.lift_in_module(self.module, pc) {
            Ok(mut b) => {
                b.insts.shrink_to_fit();
                Insn::Lifted(Arc::new(b))
            }
            Err(e) => Insn::Failed(e),
        };
        let i = memo.map_or_else(lift, |m| m.block(pc, lift));
        self.cache.insert(pc, i.clone());
        i
    }
}

/// How many locks [`Shared`] spreads its instructions over.
const SHARDS: usize = 64;

/// Lifted instructions by address for every thread lifting the functions
/// of one module at once, so each instruction is lifted once and one block
/// serves every function that holds it. Lifting an instruction depends only
/// on its address and bytes, so the blocks are the ones a lifter of its own
/// would make.
struct Shared<'a> {
    fe: &'a (dyn Frontend + Sync),
    module: &'a Module,
    shards: Vec<std::sync::Mutex<HashMap<u64, Insn, PcHash>>>,
}

impl<'a> Shared<'a> {
    fn new(fe: &'a (dyn Frontend + Sync), module: &'a Module) -> Shared<'a> {
        Shared {
            fe,
            module,
            shards: (0..SHARDS).map(|_| std::sync::Mutex::default()).collect(),
        }
    }

    fn shard(&self, pc: u64) -> std::sync::MutexGuard<'_, HashMap<u64, Insn, PcHash>> {
        let k = (pc.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> 58) as usize % SHARDS;
        self.shards[k]
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    fn get(&self, pc: u64) -> Insn {
        if let Some(i) = self.shard(pc).get(&pc) {
            return i.clone();
        }
        let mut lone = Lifter::new(self.fe, self.module, &NO_PADS);
        let i = lone.get(pc);
        self.shard(pc).entry(pc).or_insert(i).clone()
    }

    fn lift(&self, o: &Outline) -> Function {
        Function {
            entry: o.entry,
            name: o.name.clone(),
            kind: o.kind,
            insts: o.pcs().map(|pc| (pc, self.get(pc))).collect(),
            tables: o.tables.clone(),
            pads: o.pads.clone(),
        }
    }
}

/// Each of `outlines` lifted again with `fe` from `module`, in order, on up
/// to the `jobs` setting's threads, as [`Outline::lift`] gives them; every
/// instruction is lifted once and its block shared by all the functions
/// that hold it.
pub fn lift_all(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    outlines: &[&Outline],
) -> Vec<Function> {
    let shared = Shared::new(fe, module);
    grouped(outlines, |group| {
        group.iter().map(|o| shared.lift(o)).collect()
    })
}

/// The constant addresses a computed transfer of `b` can go to by its own
/// block ([`relift_ir::Block::select_targets`]): a conditional return or
/// computed jump (PowerPC `beqlr`, `bnectr`) leaves to `select(cond, LR,
/// next)`, whose constant arm is the fall-through.
pub fn select_targets(b: &relift_ir::Block) -> Vec<u64> {
    b.select_targets()
}

/// The successors of `insn` inside the function whose entry is
/// `entry`: fall-through, branch targets and return points, but not call
/// targets, other entries (tail calls) or addresses outside code.
pub fn successors(module: &Module, entries: &BTreeSet<u64>, entry: u64, insn: &Insn) -> Vec<u64> {
    let Insn::Lifted(b) = insn else {
        return Vec::new();
    };
    let inside = |t: u64| module.is_code(t) && (t == entry || !entries.contains(&t));
    let mut out = Vec::new();
    match b.exit.flow {
        Flow::Return => out.extend(select_targets(b)),
        Flow::Call { ret } => {
            if module.is_code(ret) {
                out.push(ret);
            }
        }
        Flow::Jump | Flow::Trap(_) => match b.exit.next {
            Next::Const(t) => out.push(t),
            Next::Select {
                taken, not_taken, ..
            } => {
                out.push(taken);
                out.push(not_taken);
            }
            Next::Dynamic(_) => out.extend(select_targets(b)),
        },
    }
    out.retain(|t| inside(*t));
    out
}

/// The landing pads of a module by the address of the call they serve.
type Pads = BTreeMap<u64, Vec<u64>>;

static NO_PADS: Pads = BTreeMap::new();

fn module_pads(module: &Module) -> Pads {
    let mut by_site: Pads = BTreeMap::new();
    for p in &module.pads {
        by_site.entry(p.site).or_default().push(p.addr);
    }
    by_site
}

/// A function's instructions, its jump tables and its landing pads.
type Extent = (BTreeMap<u64, Insn>, BTreeMap<u64, Vec<u64>>, BTreeSet<u64>);

/// The return points of the calls in `insts` that begin with the compiler's
/// unreachable marker ([`Frontend::unreachable_trap`],
/// [`Frontend::unreachable_insn`]): the call never returns, so dataflow
/// carries no facts there. Discovery still follows the edge, and the code
/// at the return point is lifted and stays resumable; another path into it
/// brings its own facts.
pub(crate) fn dead_returns(fe: &dyn Frontend, insts: &BTreeMap<u64, Insn>) -> BTreeSet<u64> {
    insts
        .values()
        .filter_map(|i| match i {
            Insn::Lifted(b) => match b.exit.flow {
                Flow::Call { ret } => Some(ret),
                _ => None,
            },
            Insn::Failed(_) => None,
        })
        .filter(|ret| match insts.get(ret) {
            Some(Insn::Lifted(b)) => matches!(b.exit.flow, Flow::Trap(c) if fe.unreachable_trap(c)),
            Some(Insn::Failed(f)) => fe.unreachable_insn(f),
            None => false,
        })
        .collect()
}

/// The instructions of `insts` that `entry` and the landing pads `pads` reach without crossing a call
/// whose return point is in `dead` ([`dead_returns`]).
pub(crate) fn live_from(
    insts: &BTreeMap<u64, Insn>,
    tables: &BTreeMap<u64, Vec<u64>>,
    pads: &BTreeSet<u64>,
    entry: u64,
    dead: &BTreeSet<u64>,
) -> BTreeSet<u64> {
    let mut live = BTreeSet::new();
    let mut work: Vec<u64> = std::iter::once(entry).chain(pads.iter().copied()).collect();
    while let Some(pc) = work.pop() {
        let Some(Insn::Lifted(b)) = insts.get(&pc) else {
            continue;
        };
        if !live.insert(pc) {
            continue;
        }
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => work.extend(b.select_targets()),
            (Flow::Call { ret }, _) => {
                if !dead.contains(&ret) {
                    work.push(ret);
                }
            }
            (_, Next::Const(t)) => work.push(t),
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                work.push(taken);
                work.push(not_taken);
            }
            (_, Next::Dynamic(_)) => {
                work.extend(tables.get(&pc).into_iter().flatten());
                work.extend(b.select_targets());
            }
        }
    }
    live
}

/// Lifts the extent of the function at `entry`: everything reachable over
/// [`successors`], over the jump tables found in it and from the landing
/// pads that serve its calls.
fn extent(lifter: &mut Lifter<'_>, entries: &BTreeSet<u64>, entry: u64) -> Extent {
    extent_with_copies(lifter, entries, entry, true)
}

fn extent_with_copies(
    lifter: &mut Lifter<'_>,
    entries: &BTreeSet<u64>,
    entry: u64,
    allow: bool,
) -> Extent {
    let mut copies = BTreeSet::new();
    let mut insts: BTreeMap<u64, Insn> = BTreeMap::new();
    let mut tables: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
    let mut tried: BTreeMap<u64, usize> = BTreeMap::new();
    let mut pads: BTreeSet<u64> = BTreeSet::new();
    let mut work = vec![entry];
    let preserved = lifter.fe.preserved();
    loop {
        while let Some(pc) = work.pop() {
            if insts.contains_key(&pc) || !lifter.module.is_code(pc) {
                continue;
            }
            let i = lifter.get(pc);
            work.extend(successors(lifter.module, entries, entry, &i));
            insts.insert(pc, i);
        }
        let new_pads: Vec<u64> = lifter
            .pads
            .range(entry..)
            .filter(|(site, _)| insts.contains_key(site))
            .flat_map(|(_, p)| p.iter().copied())
            .filter(|p| !pads.contains(p) && !entries.contains(p))
            .collect();
        if !new_pads.is_empty() {
            pads.extend(new_pads.iter().copied());
            work.extend(new_pads);
            continue;
        }
        let mut jumps: Vec<(u64, Arc<Block>)> = insts
            .iter()
            .filter(|(pc, _)| tables.get(pc).is_none_or(Vec::is_empty))
            .filter(|(pc, _)| tried.get(pc) != Some(&insts.len()))
            .filter_map(|(pc, i)| match i {
                Insn::Lifted(b)
                    if b.exit.flow == Flow::Jump && matches!(b.exit.next, Next::Dynamic(_)) =>
                {
                    Some((*pc, b.clone()))
                }
                _ => None,
            })
            .collect();
        let verify = jumps.is_empty();
        if verify {
            if copies.is_empty() {
                break;
            }
            jumps.extend(copies.iter().filter_map(|pc| match &insts[pc] {
                Insn::Lifted(b) => Some((*pc, b.clone())),
                Insn::Failed(_) => None,
            }));
        }
        let dead = dead_returns(lifter.fe, &insts);
        let live = live_from(&insts, &tables, &pads, entry, &dead);
        let calls: Vec<u64> = insts
            .values()
            .filter_map(|i| match i {
                Insn::Lifted(b) => match (b.exit.flow, b.exit.next) {
                    (Flow::Call { .. }, Next::Const(t)) => Some(t),
                    _ => None,
                },
                Insn::Failed(_) => None,
            })
            .collect();
        let kept: HashMap<u64, Option<Vec<Reg>>> =
            calls.into_iter().map(|t| (t, lifter.kept_by(t))).collect();
        let kept_by = |t: u64| kept.get(&t).cloned().flatten();
        let start = lifter.module.entry_regs.at(entry);
        let states =
            consts::in_states(&insts, &tables, (entry, start), &preserved, &dead, &kept_by);
        let bounds =
            ranges::in_states(&insts, &tables, entry, &preserved, &dead, &kept_by, &states);
        let bounded = |a: u64| bounds.get(&a).cloned().unwrap_or_default();
        let sp = lifter.fe.stack_pointer();
        let stack = std::cell::OnceCell::new();
        let frames = || {
            stack.get_or_init(|| {
                sp.map(|r| {
                    consts::stack_frames(
                        &insts,
                        &tables,
                        entry,
                        &preserved,
                        &dead,
                        (r, lifter.fe.address_bits()),
                        &kept_by,
                    )
                })
                .unwrap_or_default()
            })
        };
        let known = |a: u64| {
            let mut regs = states.get(&a).cloned().unwrap_or_default();
            for (k, v) in frames().regs(a) {
                regs.entry(k).or_insert(v);
            }
            regs
        };
        let frame = |r: Reg, at: u64| {
            let mut slots = consts::frame_slots(&insts, &states, r);
            slots.extend(frames().slots(r, at));
            slots
        };
        let module = lifter.module;
        let fe = lifter.fe;
        let stack_regs = |a: u64| frames().stack_regs(a);
        // Every instruction's predecessors, for a table walk's check of what
        // else enters its body; the marker at a dead return is not one.
        let mut pred_map: BTreeMap<u64, Vec<(u64, Arc<Block>)>> = BTreeMap::new();
        for (&a, i) in &insts {
            let Insn::Lifted(b) = i else {
                continue;
            };
            if dead.contains(&a) {
                continue;
            }
            let mut to: Vec<u64> = match (b.exit.flow, b.exit.next) {
                (Flow::Return, _) => b.select_targets(),
                (Flow::Call { ret }, _) => vec![ret],
                (_, Next::Const(t)) => vec![t],
                (
                    _,
                    Next::Select {
                        taken, not_taken, ..
                    },
                ) => vec![taken, not_taken],
                (_, Next::Dynamic(_)) => tables
                    .get(&a)
                    .into_iter()
                    .flatten()
                    .copied()
                    .chain(b.select_targets())
                    .collect(),
            };
            to.dedup();
            for t in to {
                pred_map.entry(t).or_default().push((a, b.clone()));
            }
        }
        let stack_slots = |r: Reg, at: u64| frames().slots(r, at);
        let mut found = false;
        let mut resolved = Vec::new();
        for (pc, b) in jumps {
            let granule = fe.granule();
            // The walk back from the jump uses only instructions the entry reaches without crossing
            // a call that never returns: what follows such a call's trap (data the compiler put
            // there, a table) is lifted but tells nothing about the jump.
            let usable = |a: u64| !live.contains(&pc) || live.contains(&a);
            let preds = |a: u64| {
                pred_map
                    .get(&a)
                    .into_iter()
                    .flatten()
                    .filter(|(p, _)| usable(*p))
                    .cloned()
                    .collect::<Vec<_>>()
            };
            let used = std::cell::Cell::new(false);
            let facts = tables::Known {
                copied: allow.then_some(&used),
                external: &|a| a == entry || pads.contains(&a),
                stack_regs: &stack_regs,
                regs: &known,
                bounds: &bounded,
                frame: &frame,
                fe,
                preds: &preds,
                stack: &stack_slots,
            };
            let mut at = |next: u64| {
                if granule != 1 {
                    let falls = |b: &Block| match b.exit.next {
                        Next::Const(t) => t == next && matches!(b.exit.flow, Flow::Jump),
                        Next::Select {
                            taken, not_taken, ..
                        } => taken == next || not_taken == next,
                        Next::Dynamic(_) => false,
                    };
                    for a in fe.fallthrough_sources(next) {
                        if let Insn::Lifted(b) = lifter.get(a)
                            && usable(a)
                            && falls(&b)
                        {
                            return Some((a, b));
                        }
                    }
                }
                let known = insts
                    .range(..next)
                    .rev()
                    .take(16)
                    .find_map(|(&a, i)| match i {
                        Insn::Lifted(b) if a + u64::from(b.len) == next && usable(a) => {
                            Some((a, b.clone()))
                        }
                        _ => None,
                    });
                if known.is_some() || granule == 1 {
                    return known;
                }
                let a = next.checked_sub(granule)?;
                match lifter.get(a) {
                    Insn::Lifted(b) => Some((a, b)),
                    Insn::Failed(_) => None,
                }
            };
            let entering = |a: u64| {
                insts.iter().find_map(|(&at, i)| match i {
                    Insn::Lifted(b) if usable(at) => match b.exit.next {
                        Next::Select { taken, .. } if taken == a => Some(b.clone()),
                        _ => None,
                    },
                    _ => None,
                })
            };
            let t = tables::resolve(module, pc, &b, &mut at, &entering, &facts).unwrap_or_default();
            if verify {
                if !used.get() || tables.get(&pc) != Some(&t) {
                    return extent_with_copies(lifter, entries, entry, false);
                }
            } else if used.get() {
                copies.insert(pc);
            }
            resolved.push((pc, t));
        }
        if verify {
            break;
        }
        for (pc, t) in resolved {
            work.extend(
                t.iter()
                    .copied()
                    .filter(|a| *a == entry || !entries.contains(a)),
            );
            found |= !t.is_empty();
            tried.insert(pc, insts.len());
            tables.insert(pc, t);
        }
        if !found && copies.is_empty() {
            break;
        }
    }
    tables.retain(|_, t| !t.is_empty());
    pads.retain(|p| insts.contains_key(p));
    (insts, tables, pads)
}

/// Direct call targets and computed code addresses in `insts`.
fn new_entries(
    module: &Module,
    fe: &dyn Frontend,
    insts: &BTreeMap<u64, Insn>,
    bookkeeping: &[Reg],
    seeds: &HashMap<u64, HashMap<Reg, u128>>,
) -> Vec<(u64, EntryKind)> {
    let mut out = Vec::new();
    for i in insts.values() {
        if let Insn::Lifted(b) = i
            && let (Flow::Call { .. }, Next::Const(t)) = (b.exit.flow, b.exit.next)
        {
            out.push((t, EntryKind::Called));
        }
    }
    let granule = fe.granule();
    for a in consts::code_addresses(module, granule, insts, bookkeeping, seeds) {
        if fe.plausible_entry(module, a) {
            out.push((a, EntryKind::AddressTaken));
        }
    }
    out.retain(|(a, _)| module.is_code(*a) && a % granule == 0);
    out
}

/// The code addresses `f` computes (its functions whose address is taken,
/// among other code addresses), as discovery found them; `bookkeeping` is
/// the frontend's [`Frontend::bookkeeping`].
pub fn address_taken(
    module: &Module,
    granule: u64,
    f: &Function,
    bookkeeping: &[Reg],
    preserved: &[Reg],
) -> BTreeSet<u64> {
    let seeds = consts::in_states_ignoring(
        &f.insts,
        &f.tables,
        (f.entry, module.entry_regs.at(f.entry)),
        preserved,
        &BTreeSet::new(),
        &|_| None,
        bookkeeping,
    );
    consts::code_addresses(module, granule, &f.insts, bookkeeping, &seeds)
}

/// What [`discover_with`] reports while it works.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Progress {
    /// Entries found so far, and how many of them have been explored.
    Found {
        /// Function entries known.
        entries: usize,
        /// Entries whose code has been followed.
        explored: usize,
    },
    /// Functions built so far.
    Lifted {
        /// Functions finished.
        done: usize,
        /// Functions in all.
        total: usize,
        /// Distinct addresses that failed to lift, over the finished
        /// functions.
        unlifted: usize,
    },
}

/// One function without its lifted code: where its instructions lie, its
/// jump tables and the instructions that failed to lift. [`Outline::lift`]
/// lifts it again into a [`Function`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Outline {
    /// The entry address.
    pub entry: u64,
    /// The symbol name, when the guest gave one.
    pub name: Option<String>,
    /// Why it is an entry (the first reason found, in [`EntryKind`] order).
    pub kind: EntryKind,
    /// The instruction addresses, as runs of `(first, count)` addresses one
    /// granule apart, in address order.
    pub runs: Runs,
    /// The targets of the jump tables, by the address of their computed jump.
    pub tables: BTreeMap<u64, Vec<u64>>,
    /// The landing pads that serve a call in the function and lie in its
    /// extent.
    pub pads: BTreeSet<u64>,
    /// The instructions the frontend refused, by address.
    pub failed: Vec<(u64, LiftFailure)>,
    /// The direct calls, as `(target, return address)`, in address order.
    pub calls: Vec<(u64, u64)>,
    /// The address after the last instruction.
    pub end: u64,
    /// The highest address after an instruction: [`Outline::end`] unless an
    /// earlier instruction reaches past the last one.
    pub reach: u64,
    granule: u64,
}

impl Outline {
    fn new(entry: u64, kind: EntryKind, granule: u64, ext: &Extent) -> Outline {
        Outline::of_parts(entry, kind, granule, &ext.0, &ext.1, &ext.2)
    }

    /// The outline of `f`, whose instructions lie `granule` bytes apart.
    pub fn of(f: &Function, granule: u64) -> Outline {
        let mut o = Outline::of_parts(f.entry, f.kind, granule, &f.insts, &f.tables, &f.pads);
        o.name.clone_from(&f.name);
        o
    }

    fn of_parts(
        entry: u64,
        kind: EntryKind,
        granule: u64,
        insts: &BTreeMap<u64, Insn>,
        tables: &BTreeMap<u64, Vec<u64>>,
        pads: &BTreeSet<u64>,
    ) -> Outline {
        let mut runs = Runs::new(entry);
        let mut open: Option<(u64, u32)> = None;
        for &pc in insts.keys() {
            open = match open {
                Some((first, n)) if first + u64::from(n) * granule == pc && n < u32::MAX => {
                    Some((first, n + 1))
                }
                Some((first, n)) => {
                    runs.push(first, n);
                    Some((pc, 1))
                }
                None => Some((pc, 1)),
            };
        }
        if let Some((first, n)) = open {
            runs.push(first, n);
        }
        runs.shrink();
        let failed = insts
            .iter()
            .filter_map(|(&pc, i)| match i {
                Insn::Failed(e) => Some((pc, e.clone())),
                Insn::Lifted(_) => None,
            })
            .collect();
        let calls = insts
            .values()
            .filter_map(|i| match i {
                Insn::Lifted(b) => match (b.exit.flow, b.exit.next) {
                    (Flow::Call { ret }, Next::Const(t)) => Some((t, ret)),
                    _ => None,
                },
                Insn::Failed(_) => None,
            })
            .collect();
        let after = |(pc, i): (&u64, &Insn)| match i {
            Insn::Lifted(b) => pc + u64::from(b.len),
            Insn::Failed(_) => pc + granule,
        };
        let end = insts.iter().next_back().map_or(entry, after);
        let reach = insts.iter().map(after).max().unwrap_or(entry).max(end);
        Outline {
            entry,
            name: None,
            kind,
            runs,
            tables: tables.clone(),
            pads: pads.clone(),
            failed,
            calls,
            end,
            reach,
            granule,
        }
    }

    /// The instruction addresses, in order.
    pub fn pcs(&self) -> impl Iterator<Item = u64> + '_ {
        let g = self.granule;
        self.runs
            .iter()
            .flat_map(move |(first, n)| (0..u64::from(n)).map(move |k| first + k * g))
    }

    /// The number of instructions.
    pub fn len(&self) -> usize {
        self.runs.iter().map(|r| r.1 as usize).sum()
    }

    /// Whether the function has no instructions.
    pub fn is_empty(&self) -> bool {
        self.runs.is_empty()
    }

    /// Whether `pc` is one of the function's instructions.
    pub fn contains(&self, pc: u64) -> bool {
        for (first, n) in self.runs.iter() {
            if first > pc {
                return false;
            }
            let off = pc - first;
            if off.is_multiple_of(self.granule) && off / self.granule < u64::from(n) {
                return true;
            }
        }
        false
    }

    /// The guest bytes from the entry to the end of the last instruction,
    /// as [`Function::span`] gives them.
    pub fn span(&self) -> u64 {
        self.end.saturating_sub(self.entry)
    }

    /// Lifts the function's instructions again with `fe` from `module`, the
    /// frontend and module that outlined it.
    pub fn lift(&self, fe: &dyn Frontend, module: &Module) -> Function {
        self.lift_with(&mut Lifter::new(fe, module, &NO_PADS))
    }

    fn lift_with(&self, lifter: &mut Lifter<'_>) -> Function {
        Function {
            entry: self.entry,
            name: self.name.clone(),
            kind: self.kind,
            insts: self.pcs().map(|pc| (pc, lifter.get(pc))).collect(),
            tables: self.tables.clone(),
            pads: self.pads.clone(),
        }
    }
}

/// `f` of each of `outlines` lifted again with `fe` from `module`, in
/// order, on up to the `jobs` setting's threads. Functions lifted at the same time
/// share the blocks of the instructions they have in common.
pub fn each_lifted<R: Send>(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    outlines: &[&Outline],
    f: impl Fn(&Outline, &Function) -> R + Sync,
) -> Vec<R> {
    grouped(outlines, |group| {
        let mut out = Vec::with_capacity(group.len());
        lift_each(fe, module, group, &mut |o, l| out.push(f(o, l)));
        out
    })
}

/// Calls `f` with each of `outlines` lifted again with `fe` from `module`,
/// in order, on this thread; a function shares the blocks of the
/// instructions it has in common with the one before.
pub fn lift_each(
    fe: &dyn Frontend,
    module: &Module,
    outlines: &[&Outline],
    f: &mut dyn FnMut(&Outline, &Function),
) {
    let mut lifter = Lifter::new(fe, module, &NO_PADS);
    for (k, o) in outlines.iter().enumerate() {
        f(o, &o.lift_with(&mut lifter));
        match outlines.get(k + 1) {
            Some(next) => {
                // Both are in address order: one walk along `next`.
                let mut at = next.pcs().peekable();
                lifter.cache.retain(|pc, _| {
                    while at.next_if(|a| a < pc).is_some() {}
                    at.peek() == Some(pc)
                });
            }
            None => lifter.cache.clear(),
        }
    }
}

/// The functions of one module as outlines, without their lifted code.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Layout {
    /// The functions by entry address.
    pub functions: BTreeMap<u64, Outline>,
}

impl Layout {
    /// The outlines of the functions of `a`, whose instructions lie
    /// `granule` bytes apart.
    pub fn of(a: &Analysis, granule: u64) -> Layout {
        Layout {
            functions: a
                .functions
                .values()
                .map(|f| (f.entry, Outline::of(f, granule)))
                .collect(),
        }
    }

    /// The functions of the layout lifted again with `fe` from `module`.
    pub fn lift(&self, fe: &(dyn Frontend + Sync), module: &Module) -> Analysis {
        let all: Vec<&Outline> = self.functions.values().collect();
        Analysis {
            functions: lift_all(fe, module, &all)
                .into_iter()
                .map(|f| (f.entry, f))
                .collect(),
        }
    }

    /// Whether `addr` is a function entry.
    pub fn is_entry(&self, addr: u64) -> bool {
        self.functions.contains_key(&addr)
    }
}

/// Finds the functions of `module` with frontend `fe`.
pub fn discover(fe: &(dyn Frontend + Sync), module: &Module) -> Analysis {
    discover_with(fe, module, &mut |_| {})
}

/// As [`discover`], calling `on` after every entry explored and every
/// function built.
pub fn discover_with(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    on: &mut dyn FnMut(Progress),
) -> Analysis {
    let layout = outline_with(fe, module, on);
    Analysis {
        functions: lift_all(fe, module, &layout.functions.values().collect::<Vec<_>>())
            .into_iter()
            .map(|f| (f.entry, f))
            .collect(),
    }
}

/// Finds the functions of `module` with frontend `fe` as [`discover`] does,
/// keeping only their outlines; calls `on` as [`discover_with`] does.
pub fn outline_with(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    on: &mut dyn FnMut(Progress),
) -> Layout {
    outline_visit(fe, module, on, &|_| ()).0
}

fn add_roots(
    module: &Module,
    granule: u64,
    kinds: &mut BTreeMap<u64, EntryKind>,
    names: &mut BTreeMap<u64, String>,
) {
    for r in &module.roots {
        if !module.is_code(r.addr) || r.addr % granule != 0 {
            continue;
        }
        let kind = match r.kind {
            RootKind::Computed => EntryKind::AddressTaken,
            other => EntryKind::Root(other),
        };
        let k = kinds.entry(r.addr).or_insert(kind);
        *k = (*k).min(kind);
        if let Some(n) = &r.name {
            names.entry(r.addr).or_insert_with(|| n.clone());
        }
    }
}

/// As [`outline_with`], also giving `visit` of each function while it is
/// lifted, in entry order.
pub fn outline_visit<T: Send>(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    on: &mut dyn FnMut(Progress),
    visit: &(dyn Fn(&Function) -> T + Sync),
) -> (Layout, Vec<T>) {
    let granule = fe.granule();
    let mut kinds: BTreeMap<u64, EntryKind> = BTreeMap::new();
    let mut names: BTreeMap<u64, String> = BTreeMap::new();
    add_roots(module, granule, &mut kinds, &mut names);
    let none = Known {
        skip: &BTreeMap::new(),
        covered: &BTreeSet::new(),
    };
    explore(fe, module, kinds, none, &names, on, visit)
}

/// The functions that become reachable in `module` from `roots` when
/// `known` (every entry of an earlier analysis, by kind) is already lifted:
/// discovery as [`discover`] does it, starting from the roots and stopping
/// at known entries, which it neither explores nor returns. Each root not
/// already known is a [`RootKind::Hint`] entry. A root inside the extent of
/// a known function gets a function of its own; the known one keeps its
/// copy of the code.
pub fn discover_more(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    known: &BTreeMap<u64, EntryKind>,
    roots: &[u64],
) -> Analysis {
    discover_more_leaving(fe, module, known, &BTreeSet::new(), roots)
}

/// [`discover_more`] where a function also stops at every address of `covered`, the instructions the known
/// functions hold that are not entries: discovery leaves for covered code instead of copying it. Unlike a known
/// entry, a covered address that the new code reaches as a function entry (a direct call, a computed address, a
/// jump table or a landing pad that lands on it) still gets a function of its own, which holds the instruction there
/// and leaves at the next covered one: a computed jump into the middle of a known function needs an entry to land on.
pub fn discover_more_leaving(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    known: &BTreeMap<u64, EntryKind>,
    covered: &BTreeSet<u64>,
    roots: &[u64],
) -> Analysis {
    let layout = outline_more_leaving(fe, module, known, covered, roots);
    Analysis {
        functions: lift_all(fe, module, &layout.functions.values().collect::<Vec<_>>())
            .into_iter()
            .map(|f| (f.entry, f))
            .collect(),
    }
}

/// As [`discover_more_leaving`], keeping only the outlines of the functions
/// it finds: the same functions, unlifted.
pub fn outline_more_leaving(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    known: &BTreeMap<u64, EntryKind>,
    covered: &BTreeSet<u64>,
    roots: &[u64],
) -> Layout {
    let granule = fe.granule();
    let mut kinds = known.clone();
    for &r in roots {
        if module.is_code(r) && r % granule == 0 {
            kinds.entry(r).or_insert(EntryKind::Root(RootKind::Hint));
        }
    }
    let (layout, _) = explore(
        fe,
        module,
        kinds,
        Known {
            skip: known,
            covered,
        },
        &BTreeMap::new(),
        &mut |_| {},
        &|_| (),
    );
    layout
}

/// Entries per worker allowed ahead of the ordered discovery merge, and
/// entries checked in each final pass batch. Group boundaries stay fixed
/// because each group shares its own proof cache.
const STEP: usize = 512;

/// What an exploration takes as already lifted.
#[derive(Clone, Copy)]
struct Known<'a> {
    /// Entries of an earlier analysis: neither explored nor returned.
    skip: &'a BTreeMap<u64, EntryKind>,
    /// Instructions of the functions behind them that are not entries: a function stops at each.
    covered: &'a BTreeSet<u64>,
}

/// Explores every entry of `kinds` not in `skip` until no new entry
/// appears, then outlines every function not in `skip`, giving `visit` of
/// each while it is lifted.
fn explore<T: Send>(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    mut kinds: BTreeMap<u64, EntryKind>,
    known: Known<'_>,
    names: &BTreeMap<u64, String>,
    on: &mut dyn FnMut(Progress),
    visit: &(dyn Fn(&Function) -> T + Sync),
) -> (Layout, Vec<T>) {
    let granule = fe.granule();
    let pads = module_pads(module);
    let memo = memo::Memo::new();
    let (skip, covered) = (known.skip, known.covered);
    let mut explored: HashMap<u64, (Outline, T)> = HashMap::new();
    let outline = |e: u64, kind: EntryKind, ext: Extent| {
        let o = Outline::new(e, kind, granule, &ext);
        let f = Function {
            entry: e,
            name: names.get(&e).cloned(),
            kind,
            insts: ext.0,
            tables: ext.1,
            pads: ext.2,
        };
        (o, visit(&f))
    };
    // A function's extent stops at the entries of other functions, except
    // at addresses only known as computed values: those are often labels
    // inside a function (a jump-table base or a loop head taken with adr),
    // and cutting there would lose the state the code before them set up.
    // They still get a function of their own for indirect jumps to them.
    let mut entries: BTreeSet<u64> = kinds
        .iter()
        .filter(|(_, k)| **k != EntryKind::AddressTaken)
        .map(|(&a, _)| a)
        .collect();
    entries.extend(covered.iter().copied());
    let mut todo: Vec<_> = kinds
        .iter()
        .filter(|(e, _)| !skip.contains_key(*e))
        .map(|(&e, &kind)| (e, kind))
        .collect();
    let mut next = Vec::new();
    while !todo.is_empty() {
        let groups: Vec<_> = todo.chunks(GROUP).collect();
        let jobs = relift_proc::workers::jobs().min(groups.len());
        relift_proc::workers::ordered_with(
            jobs,
            &groups,
            jobs.saturating_mul(STEP / GROUP).min(groups.len()),
            |group| {
                let mut lifter = Lifter::new(fe, module, &pads);
                lifter.memo = Some(&memo);
                let bookkeeping = fe.bookkeeping();
                let preserved = fe.preserved();
                group
                    .iter()
                    .enumerate()
                    .map(|(k, &(e, kind))| {
                        let ext = extent(&mut lifter, &entries, e);
                        let calls: BTreeSet<u64> = ext
                            .0
                            .values()
                            .filter_map(|i| match i {
                                Insn::Lifted(b) => match (b.exit.flow, b.exit.next) {
                                    (Flow::Call { .. }, Next::Const(t)) => Some(t),
                                    _ => None,
                                },
                                Insn::Failed(_) => None,
                            })
                            .collect();
                        let kept: HashMap<u64, Option<Vec<Reg>>> =
                            calls.into_iter().map(|t| (t, lifter.kept_by(t))).collect();
                        let dead = dead_returns(fe, &ext.0);
                        let seeds = consts::in_states_ignoring(
                            &ext.0,
                            &ext.1,
                            (e, module.entry_regs.at(e)),
                            &preserved,
                            &dead,
                            &|t| kept.get(&t).cloned().flatten(),
                            &bookkeeping,
                        );
                        let new = new_entries(module, fe, &ext.0, &bookkeeping, &seeds);
                        let o = outline(e, kind, ext);
                        lifter.keep_from(group.get(k + 1).map(|n| n.0));
                        (o, new)
                    })
                    .collect::<Vec<_>>()
            },
            |found| {
                for ((o, v), new) in found {
                    for (a, k) in new {
                        if let std::collections::btree_map::Entry::Vacant(slot) = kinds.entry(a) {
                            slot.insert(k);
                            next.push((a, k));
                        }
                    }
                    explored.insert(o.entry, (o, v));
                    on(Progress::Found {
                        entries: kinds.len(),
                        explored: skip.len() + explored.len(),
                    });
                }
            },
        );
        next.sort_unstable_by_key(|&(a, _)| a);
        entries.extend(
            next.iter()
                .filter(|(_, k)| *k != EntryKind::AddressTaken)
                .map(|&(a, _)| a),
        );
        todo.clear();
        std::mem::swap(&mut todo, &mut next);
    }
    let all: Vec<(u64, EntryKind)> = kinds
        .into_iter()
        .filter(|(a, _)| !skip.contains_key(a))
        .collect();
    let total = all.len();
    let mut failed: HashSet<u64> = HashSet::new();
    let mut functions = BTreeMap::new();
    let mut visited = Vec::with_capacity(total);
    let mut n = 0;
    for step in all.chunks(STEP) {
        let kept: Vec<Option<(Outline, T)>> = step
            .iter()
            .map(|(e, kind)| {
                explored.remove(e).filter(|(o, _)| {
                    o.kind == *kind && o.pcs().all(|a| a == *e || !entries.contains(&a))
                })
            })
            .collect();
        let redo: Vec<(u64, EntryKind)> = step
            .iter()
            .zip(&kept)
            .filter(|(_, k)| k.is_none())
            .map(|(x, _)| *x)
            .collect();
        let mut redone = grouped(&redo, |group| {
            let mut lifter = Lifter::new(fe, module, &pads);
            lifter.memo = Some(&memo);
            group
                .iter()
                .enumerate()
                .map(|(k, &(e, kind))| {
                    let o = outline(e, kind, extent(&mut lifter, &entries, e));
                    lifter.keep_from(group.get(k + 1).map(|n| n.0));
                    o
                })
                .collect()
        })
        .into_iter();
        for k in kept {
            let Some((mut o, v)) = k.or_else(|| redone.next()) else {
                continue;
            };
            visited.push(v);
            o.name = names.get(&o.entry).cloned();
            failed.extend(o.failed.iter().map(|(pc, _)| *pc));
            n += 1;
            on(Progress::Lifted {
                done: n,
                total,
                unlifted: failed.len(),
            });
            functions.insert(o.entry, o);
        }
    }
    (Layout { functions }, visited)
}

/// How many neighboring items one thread takes at a time in [`grouped`]:
/// neighboring functions often share code, which a group lifts once.
const GROUP: usize = 16;

/// `f` of each group of up to [`GROUP`] neighboring items of `items`,
/// flattened in order, on up to the `jobs` setting's threads; `f` gives one result
/// per item of its group.
fn grouped<T: Sync, R: Send>(items: &[T], f: impl Fn(&[T]) -> Vec<R> + Sync) -> Vec<R> {
    let groups: Vec<&[T]> = items.chunks(GROUP).collect();
    parallel(&groups, |g| f(g)).into_iter().flatten().collect()
}

/// `f` of every item of `items`, in order, on up to the `jobs` setting's threads.
pub fn parallel<T: Sync, R: Send>(items: &[T], f: impl Fn(&T) -> R + Sync) -> Vec<R> {
    relift_proc::workers::parallel(items, f)
}

#[cfg(test)]
mod tests;

#[cfg(test)]
mod incremental_tests;
