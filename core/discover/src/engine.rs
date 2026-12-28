//! Recursive descent over abstract states, per frame: a function entered
//! with a context of constant argument slots. Calls resume with the
//! callee's return summaries; indirect transfers are resolved from
//! constants, ROM tables indexed by an unknown, pushed return addresses,
//! code pointers stored to RAM (flow-insensitively, replayed into every
//! site that loads the same cell) and pointers the callers pass.

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_ir::{Flow, Next, Op};

use crate::arch::{Arch, Kind};
use crate::eval::{self, Done, Exit, Loc, Mem, State, Stop};
pub use crate::evidence::Risks;
use crate::sym::{Expr, Facts};
use crate::val::{self, Tab, Val};

pub mod mapped;

/// The constant argument slots of a call context.
pub type Sig = Rc<[(u16, u32)]>;

/// A frame's index.
pub type Fid = usize;

/// A flow-insensitive memory cell.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Key {
    Ram(u32, u8),
    Fld(u32, u8),
    RTab(u32, u8),
    Stk(u32, u32, u8),
}

impl Key {
    fn of(v: &Val) -> Option<Key> {
        match v {
            Val::Ram(a, s) => Some(Key::Ram(*a, *s)),
            Val::Fld(a, s) => Some(Key::Fld(*a, *s)),
            Val::RTab(a, s) => Some(Key::RTab(*a, *s)),
            Val::Stk(f, o, s) => Some(Key::Stk(*f, *o, *s)),
            _ => None,
        }
    }

    fn size(self) -> u8 {
        match self {
            Key::Ram(_, s) | Key::Fld(_, s) | Key::RTab(_, s) | Key::Stk(_, _, s) => s,
        }
    }
}

/// Where a value a frame stores comes from in each caller.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum ArgSrc {
    /// The ROM long at a pointer slot plus an offset.
    Load(u16, u32),
    /// A slot's value.
    Reg(u16),
    /// The caller's stack at its stack pointer plus an offset.
    Stack(u32),
}

/// How an indirect transfer goes on.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Via {
    Jump,
    Call(u64),
}

/// A frame: entry, context and how it was found.
pub struct Frame {
    pub entry: u32,
    pub sig: Sig,
}

struct Pend {
    caller: Fid,
    site: u64,
    retpc: u64,
    ctx: State,
}

struct Summary {
    target: Val,
    state: State,
    updates: u16,
}

/// An indirect transfer and what resolved it.
#[derive(Clone, Debug, Default)]
pub struct Site {
    /// `jump` or `call`.
    pub kind: &'static str,
    /// How the targets were found, or why none were.
    pub how: BTreeSet<String>,
    /// All discovery seeds, including heuristic candidates.
    pub targets: BTreeSet<u32>,
    /// Only targets justified by a complete table proof or a direct edge.
    pub proven: BTreeSet<u32>,
}

impl Site {
    /// Plausible entries are seeds, not a proof of completeness.
    #[must_use]
    pub fn unresolved(&self) -> bool {
        self.how.contains("unproven-writes")
            || self.how.contains("volatile-ram")
            || self.how.contains("volatile-stack")
            || self.missing_return_path()
    }

    fn missing_return_path(&self) -> bool {
        self.targets.is_empty()
            || self.how.contains("unknown")
            || self.how.contains("unproven-table")
            || (self.how.contains("bounded")
                && (self.proven.is_empty()
                    || self.how.contains("value-set")
                    || self.how.contains("odd-target-faults")))
    }
}

/// A device or memory access at a constant address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Access {
    /// The instruction.
    pub pc: u32,
    /// The address.
    pub addr: u32,
    /// The size in bytes.
    pub size: u8,
    /// A write.
    pub write: bool,
    /// The value written, when constant.
    pub value: Option<u32>,
}

#[derive(Clone)]
struct Watch {
    fid: Fid,
    pc: u64,
    ctx: State,
    via: Via,
}

const STORE_CAP: usize = 64;

/// The offset of a write through a pointer argument at an unknown index.
const ANY: u32 = u32::MAX;

/// The most distinct offsets a function writes through one pointer
/// argument before the rest count as writes at an unknown index (a fill
/// loop whose count the walk does not know).
const OUT_OFFSETS: usize = 8;

/// The most records of a strided RAM run a field is read from.
const RECORDS: u32 = 64;
const CTX_CAP: usize = 8;
const MAX_VISITS: u16 = 12;
const ARG_DEPTH: u8 = 6;

/// A site in frame `.0` at `.1` waiting on slot `.4` of the callers of
/// another frame, `.5` levels up.
type UpWatch = (Fid, u64, State, Via, u16, u8);

/// A site in frame `fid` at `pc` that calls through the `off` bytes of
/// what pointer `ptr` (an entry slot or stack argument of frame `of`)
/// points at, waiting for the callers of `of`.
#[derive(Clone)]
struct PtrWatch {
    fid: Fid,
    pc: u64,
    ctx: State,
    via: Via,
    ptr: Val,
    off: u32,
    depth: u8,
}

/// A state's place: frame, block address and the stack depth it is kept
/// apart by ([`ANY_DEPTH`] when the stack pointer is not a known offset).
/// Separate finite register targets from unknown ones at jumps and RAM pointer stores.
type SKey = (Fid, u64, u32, bool, Option<u64>);

/// The depth of states whose stack pointer is not a known offset.
const ANY_DEPTH: u32 = u32::MAX;

/// The most stack depths kept apart at one block of a frame; more join.
const DEPTHS: usize = 4;

/// The tunable limits of a walk.
#[derive(Clone, Copy, Debug)]
pub struct Limits {
    pub steps: u64,
}

pub struct Engine<'a> {
    pub arch: &'a dyn Arch,
    pub frames: Vec<Frame>,
    fids: HashMap<(u32, Sig), Fid>,
    pub funcs: BTreeMap<u32, String>,
    nctx: HashMap<u32, HashSet<Sig>>,
    states: HashMap<SKey, State>,
    visits: HashMap<SKey, u16>,
    wl: VecDeque<SKey>,
    depths: HashMap<(Fid, u64), Vec<u32>>,
    labels: HashSet<u64>,
    pub found: BTreeMap<u32, u8>,
    pub frame_of: HashMap<u32, BTreeSet<Fid>>,
    rets: HashMap<Fid, Vec<Summary>>,
    pending: HashMap<Fid, Vec<Pend>>,
    pub stores: BTreeMap<Key, BTreeSet<u32>>,
    watch: HashMap<Key, Vec<Watch>>,
    dwatch: HashMap<Key, Vec<(u32, Watch)>>,
    copies: HashMap<Key, BTreeSet<Key>>,
    straddles: HashMap<Key, BTreeSet<(u32, usize)>>,
    out_updates: HashMap<(u32, (Val, u32, u8)), u16>,
    out_offsets: HashMap<(u32, Val, u8), BTreeSet<u32>>,
    dstores: HashMap<u32, BTreeSet<(u32, Key)>>,
    pub indirect: BTreeMap<u64, Site>,
    tables: HashMap<(u8, u32, u8, u32), Rc<[u32]>>,
    pub tab_bases: BTreeSet<u32>,
    datarefs: Vec<u32>,
    pub new_refs: BTreeSet<u32>,
    argwatch: HashMap<Fid, Vec<(u64, State, Via, u16)>>,
    argwatch_up: HashMap<Fid, Vec<UpWatch>>,
    argseen: HashSet<(Fid, u16, Fid, u64)>,
    argstores: HashMap<Fid, BTreeSet<(Key, ArgSrc)>>,
    taken: HashSet<(Fid, u64, u32)>,
    open_calls: Vec<(Fid, u64, u64, State)>,
    outs: HashMap<u32, BTreeMap<(Val, u32, u8), Val>>,
    by_entry: HashMap<u32, Vec<Fid>>,
    ptrwatch: HashMap<Fid, Vec<PtrWatch>>,
    ptrseen: HashSet<(Fid, Val, u32, Fid, u64)>,
    pub assumed: BTreeSet<u64>,
    pub stops: BTreeMap<u64, Stop>,
    /// The number of abstract path visits that ended at a fault.
    pub fault_paths: usize,
    pub invalid: BTreeMap<u64, Fid>,
    pub ram_targets: BTreeSet<(u32, &'static str)>,
    pub accesses: BTreeSet<Access>,
    pub writers: BTreeMap<u32, BTreeSet<Fid>>,
    watch_lo: u32,
    watch_hi: u32,
    last_byte: Option<(u64, u32, u32)>,
    cur_fid: Fid,
    cur_pc: u64,
    evidence: crate::evidence::Evidence,
    pub steps: u64,
    pub truncated: bool,
    limits: Limits,
    io_lo: u32,
}

impl<'a> Engine<'a> {
    pub fn new(arch: &'a dyn Arch, datarefs: Vec<u32>, limits: Limits) -> Engine<'a> {
        Engine {
            arch,
            frames: Vec::new(),
            fids: HashMap::new(),
            funcs: BTreeMap::new(),
            nctx: HashMap::new(),
            states: HashMap::new(),
            visits: HashMap::new(),
            wl: VecDeque::new(),
            depths: HashMap::new(),
            labels: HashSet::new(),
            found: BTreeMap::new(),
            frame_of: HashMap::new(),
            rets: HashMap::new(),
            pending: HashMap::new(),
            stores: BTreeMap::new(),
            watch: HashMap::new(),
            dwatch: HashMap::new(),
            copies: HashMap::new(),
            straddles: HashMap::new(),
            out_updates: HashMap::new(),
            out_offsets: HashMap::new(),
            dstores: HashMap::new(),
            indirect: BTreeMap::new(),
            tables: HashMap::new(),
            tab_bases: BTreeSet::new(),
            datarefs,
            new_refs: BTreeSet::new(),
            argwatch: HashMap::new(),
            argwatch_up: HashMap::new(),
            argseen: HashSet::new(),
            argstores: HashMap::new(),
            taken: HashSet::new(),
            open_calls: Vec::new(),
            outs: HashMap::new(),
            by_entry: HashMap::new(),
            ptrwatch: HashMap::new(),
            ptrseen: HashSet::new(),
            assumed: BTreeSet::new(),
            stops: BTreeMap::new(),
            fault_paths: 0,
            invalid: BTreeMap::new(),
            ram_targets: BTreeSet::new(),
            accesses: BTreeSet::new(),
            writers: BTreeMap::new(),
            last_byte: None,
            watch_lo: 1,
            watch_hi: 0,
            cur_fid: 0,
            cur_pc: 0,
            evidence: crate::evidence::Evidence::default(),
            steps: 0,
            truncated: false,
            limits,
            io_lo: u32::MAX,
        }
    }

    /// Records accesses at constant addresses from `lo` up, and the frames
    /// of the instructions that write `wlo..=whi`.
    pub fn watch_writes(&mut self, io_lo: u32, wlo: u32, whi: u32) {
        self.io_lo = io_lo;
        self.watch_lo = wlo;
        self.watch_hi = whi;
    }

    /// The frames that call `fid` and their call sites.
    pub fn callers_of(&self, fid: Fid) -> Vec<(Fid, u32)> {
        let mut v: Vec<(Fid, u32)> = self
            .pending
            .get(&fid)
            .map(|p| p.iter().map(|x| (x.caller, x.site as u32)).collect())
            .unwrap_or_default();
        v.sort_unstable();
        v.dedup();
        v
    }

    fn mask(&self) -> u32 {
        val::mask(self.arch.aw())
    }

    fn entry_ctx(&self, sig: &Sig) -> State {
        let mut regs = self.arch.entry();
        for (k, v) in sig.iter() {
            regs[usize::from(*k)] = Val::K(*v);
        }
        State {
            regs,
            mem: BTreeMap::new(),
            facts: Facts::default(),
        }
    }

    fn sig_for(&mut self, t: u32, ctx: &State) -> Sig {
        let sig: Vec<(u16, u32)> = self
            .arch
            .arg_slots()
            .iter()
            .filter_map(|k| ctx.regs[usize::from(*k)].k().map(|v| (*k, v)))
            .collect();
        if sig.is_empty() {
            return Rc::from(Vec::new());
        }
        let sig: Sig = Rc::from(sig);
        let have = self.nctx.entry(t).or_default();
        if have.contains(&sig) {
            return sig;
        }
        if have.len() >= CTX_CAP {
            return Rc::from(Vec::new());
        }
        have.insert(sig.clone());
        sig
    }

    pub fn add_frame(&mut self, t: u32, kind: &str, sig: Sig) -> Fid {
        self.funcs.entry(t).or_insert_with(|| kind.to_string());
        if let Some(f) = self.fids.get(&(t, sig.clone())) {
            return *f;
        }
        let fid = self.frames.len();
        self.frames.push(Frame {
            entry: t,
            sig: sig.clone(),
        });
        self.fids.insert((t, sig.clone()), fid);
        self.by_entry.entry(t).or_default().push(fid);
        let ctx = self.entry_ctx(&sig);
        self.push(fid, u64::from(t), ctx);
        fid
    }

    fn push(&mut self, fid: Fid, pc: u64, ctx: State) -> bool {
        self.incoming(fid, pc, ctx, None)
    }

    /// Keep unconditional jumps separate at their destination. Otherwise an unknown
    /// arm can erase another arm's constant before either block is evaluated.
    fn incoming(&mut self, fid: Fid, pc: u64, ctx: State, from: Option<u64>) -> bool {
        let depth = match ctx.regs[usize::from(self.arch.sp())] {
            Val::Sp(o) => o,
            _ => ANY_DEPTH,
        };
        let known = self.depths.entry((fid, pc)).or_default();
        let depth = if known.contains(&depth) || known.len() < DEPTHS {
            depth
        } else {
            ANY_DEPTH
        };
        if !known.contains(&depth) {
            known.push(depth);
        }
        let finite = self.arch.lift(pc).is_some_and(|ins| {
            let b = &ins.block;
            let x = match b.exit.next {
                Next::Dynamic(x) => x,
                Next::Const(_) => {
                    let Some(x) = b.insts.iter().find_map(|inst| {
                        let Op::Store { addr, value, .. } = inst.op else {
                            return None;
                        };
                        let Op::Const(a) = b.insts[addr.index()].op else {
                            return None;
                        };
                        (b.width_of(value)?.bits() == self.arch.aw()
                            && self.arch.ram(a.get() as u32).is_some())
                        .then_some(value)
                    }) else {
                        return false;
                    };
                    x
                }
                Next::Select { .. } => return false,
            };
            let Op::Get(r) = b.insts[x.index()].op else {
                return false;
            };
            !matches!(b.exit.flow, Flow::Return)
                && ctx.regs[r.index()].konst()
                && !b.insts[..x.index()]
                    .iter()
                    .any(|i| matches!(i.op, Op::Set(s, _) if s == r))
        });
        self.enqueue::<true>((fid, pc, depth, finite, from), ctx, MAX_VISITS)
    }

    fn enqueue<const SYMBOLIC: bool>(&mut self, k: SKey, ctx: State, widen_after: u16) -> bool {
        use std::collections::hash_map::Entry;
        match self.states.entry(k) {
            Entry::Occupied(mut slot) => {
                let old = slot.get();
                let v = self.visits.entry(k).or_insert(0);
                if !SYMBOLIC {
                    *v = v.saturating_add(1);
                    let st = slot.get_mut();
                    let mut changed = false;
                    for (x, y) in st.regs.iter_mut().zip(&ctx.regs) {
                        if x == y {
                            continue;
                        }
                        let n = if *v > widen_after {
                            val::widen(x, y)
                        } else {
                            x.join(y)
                        };
                        if *x != n {
                            *x = n;
                            changed = true;
                        }
                    }
                    let before = st.mem.len();
                    st.mem.retain(|loc, v| ctx.mem.get(loc) == Some(v));
                    if !changed && st.mem.len() == before {
                        return false;
                    }
                } else {
                    let nc = old.meet(&ctx, *v + 1 > widen_after);
                    if nc == *old {
                        *v += 1;
                        return false;
                    }
                    if nc.regs != old.regs || nc.mem != old.mem {
                        *v += 1;
                    }
                    slot.insert(nc);
                }
            }
            Entry::Vacant(slot) => {
                slot.insert(ctx);
            }
        }
        self.wl.push_back(k);
        true
    }

    pub fn run(&mut self) {
        self.run_round(&mut Risks::default());
    }

    /// Keep proof disqualifiers across re-discovery with refined table bounds.
    pub fn run_round(&mut self, prior: &mut Risks) {
        self.evidence.restore(&mut self.indirect);
        loop {
            self.drain();
            if self.truncated || !self.assume_returns() {
                break;
            }
        }
        self.evidence.report(self.arch, &mut self.indirect, prior);
    }

    /// Goes on after each indirect call whose targets are still unknown,
    /// as if it returned with every data and address register unknown:
    /// the site stays unresolved in the report.
    fn assume_returns(&mut self) -> bool {
        let mut any = false;
        let open = std::mem::take(&mut self.open_calls);
        for (fid, pc, ret, ctx) in &open {
            let seeded = self
                .indirect
                .get(pc)
                .is_some_and(|s| !s.missing_return_path());
            if seeded || !self.arch.code(*ret as u32) {
                continue;
            }
            let mut st = ctx.clone();
            st.facts = Facts::default();
            let spi = usize::from(self.arch.sp());
            let pw = self.arch.aw() / 8;
            let Val::Sp(o) = st.regs[spi] else {
                continue;
            };
            for k in 0..pw {
                st.mem.remove(&Loc::Sp(o.wrapping_add(k) & self.mask()));
            }
            st.regs[spi] = Val::Sp(o.wrapping_add(pw) & self.mask());
            for k in self.arch.arg_slots() {
                st.regs[usize::from(*k)] = Val::Top;
            }
            st.mem.retain(|l, _| matches!(l, Loc::Sp(_)));
            clobber(&mut st.mem, escapes(ctx, self.arch.sp()));
            self.assumed.insert(*pc);
            self.evidence.resume(*fid, *pc, *ret, false);
            any |= self.push(*fid, *ret, st);
        }
        self.open_calls = open;
        any
    }

    /// Consume a frontier in key order, independently of queue order. New
    /// edges belong to the next frontier. Widening, context admission and
    /// publication of seeds must see the same sequence of transfers.
    fn drain(&mut self) {
        let mut frontier = Vec::new();
        while !self.wl.is_empty() {
            frontier.extend(self.wl.drain(..));
            frontier.sort_unstable();
            frontier.dedup();
            for k in frontier.drain(..) {
                let (fid, pc, ..) = k;
                let Some(ctx) = self.states.get(&k).cloned() else {
                    continue;
                };
                if self.steps == self.limits.steps {
                    self.truncated = true;
                    return;
                }
                self.block(fid, pc, ctx);
                self.steps += 1;
            }
        }
    }

    fn block(&mut self, fid: Fid, start: u64, ctx: State) {
        let mut st = ctx;
        let mut pc = start;
        let mut first = true;
        loop {
            if !first && self.depths.contains_key(&(fid, pc)) {
                self.push(fid, pc, st);
                return;
            }
            first = false;
            let arch = self.arch;
            let Some(ins) = arch.lift(pc) else {
                self.invalid.entry(pc).or_insert(fid);
                return;
            };
            if let Some(a) = arch.insn_addr(pc) {
                self.found.insert(a, ins.len);
                self.frame_of.entry(a).or_default().insert(fid);
            }
            self.cur_fid = fid;
            self.cur_pc = pc;
            let Done {
                state,
                exit,
                flow,
                stop,
                cond,
                target,
            } = eval::run_owned(arch, &ins.block, st, self);
            st = state;
            let before = st.regs.clone();
            arch.fixup(&mut st.regs);
            for (i, (a, b)) in before.iter().zip(&st.regs).enumerate() {
                if a != b {
                    st.facts.regs.remove(&(i as u16));
                }
            }
            if let Some(s) = stop {
                if let Stop::Fault(code) = s {
                    self.fault_paths += 1;
                    if let Some(target) = arch.fault_target(pc, code) {
                        self.site(pc, "exception", "vector").targets.insert(target);
                        if arch.code(target) {
                            self.add_frame(target, "exception", Rc::from(Vec::new()));
                        }
                    }
                }
                self.stops.insert(pc, s);
                return;
            }
            self.evidence.observe(pc, ins.block.exit.next, &exit);
            let next = pc + u64::from(ins.len);
            match (flow, exit) {
                (Flow::Jump, Exit::To(n)) => {
                    if Some(n) == arch.halt() {
                        self.stops.insert(pc, Stop::Halted);
                        return;
                    }
                    if n == pc {
                        if !self.push(fid, pc, st) {
                            self.stops.insert(pc, Stop::Loop);
                        }
                        return;
                    }
                    if !self.code_target(n, "jump") {
                        return;
                    }
                    if n == next && ins.kind != Kind::Bra {
                        pc = n;
                        if self.labels.contains(&pc) {
                            self.push(fid, pc, st);
                            return;
                        }
                        continue;
                    }
                    self.labels.insert(n);
                    self.incoming(fid, n, st, Some(pc));
                    return;
                }
                (
                    Flow::Jump,
                    Exit::Select {
                        taken, not_taken, ..
                    },
                ) => {
                    for (t, held) in [(taken, true), (not_taken, false)] {
                        if Some(t) == arch.halt() {
                            self.stops.insert(pc, Stop::Halted);
                            continue;
                        }
                        if self.code_target(t, "jump") {
                            self.labels.insert(t);
                            let mut s = st.clone();
                            if let Some(c) = &cond {
                                s.facts.constrain(c, held);
                            }
                            self.push(fid, t, s);
                        }
                    }
                    return;
                }
                (Flow::Jump, Exit::Dyn(v)) => {
                    if !self.bounded(fid, pc, &st, Via::Jump, &v, target.as_deref()) {
                        self.resolve(fid, pc, st, Via::Jump, &v);
                    }
                    return;
                }
                (Flow::Call { ret }, Exit::To(t)) => {
                    if ret == pc {
                        self.site(pc, "exception", "vector")
                            .targets
                            .insert(t as u32);
                        if arch.code(t as u32) {
                            self.add_frame(t as u32, "exception", Rc::from(Vec::new()));
                        }
                        self.stops.insert(pc, Stop::Exception);
                        return;
                    }
                    self.call(fid, pc, t as u32, ret, st, "call");
                    return;
                }
                (Flow::Call { ret }, Exit::Dyn(v)) => {
                    if !self.bounded(fid, pc, &st, Via::Call(ret), &v, target.as_deref()) {
                        self.resolve(fid, pc, st, Via::Call(ret), &v);
                    }
                    return;
                }
                (
                    Flow::Call { ret },
                    Exit::Select {
                        taken, not_taken, ..
                    },
                ) => {
                    for t in [taken, not_taken] {
                        self.call(fid, pc, t as u32, ret, st.clone(), "call");
                    }
                    return;
                }
                (Flow::Return, Exit::To(t)) => {
                    self.site(pc, "jump", "push-return");
                    self.take_target(fid, pc, &st, Via::Jump, t as u32, None);
                    return;
                }
                (Flow::Return, Exit::Dyn(v)) => {
                    if matches!(v, Val::Ret(_) | Val::Arg(..)) {
                        self.ret(fid, st, v);
                    } else {
                        self.site(pc, "jump", "push-return");
                        if !self.bounded(fid, pc, &st, Via::Jump, &v, target.as_deref()) {
                            self.resolve(fid, pc, st, Via::Jump, &v);
                        }
                    }
                    return;
                }
                (
                    Flow::Return,
                    Exit::Select {
                        taken, not_taken, ..
                    },
                ) => {
                    for t in [taken, not_taken] {
                        self.take_target(fid, pc, &st, Via::Jump, t as u32, None);
                    }
                    return;
                }
                (Flow::Trap(_), _) => {
                    self.fault_paths += 1;
                    self.stops.insert(pc, Stop::Fault(0));
                    return;
                }
            }
        }
    }

    fn code_target(&mut self, t: u64, kind: &'static str) -> bool {
        let Ok(t32) = u32::try_from(t) else {
            return true;
        };
        if self.arch.insn_addr(t).is_none() {
            return true;
        }
        if self.arch.code(t32) {
            return true;
        }
        self.ram_targets.insert((t32, kind));
        false
    }

    fn call(&mut self, fid: Fid, site: u64, t: u32, retpc: u64, ctx: State, kind: &str) {
        if !self.arch.code(t) {
            self.ram_targets.insert((t, "call"));
            return;
        }
        let sig = self.sig_for(t, &ctx);
        let callee = self.add_frame(t, kind, sig);
        self.pending.entry(callee).or_default().push(Pend {
            caller: fid,
            site,
            retpc,
            ctx: ctx.clone(),
        });
        for ent in self.argstores.get(&callee).cloned().unwrap_or_default() {
            self.apply_argstore(ent, &ctx, Some(fid), 0);
        }
        for (spc, sctx, via, r) in self.argwatch.get(&callee).cloned().unwrap_or_default() {
            let v = ctx.regs[usize::from(r)].clone();
            self.arg_resolve(callee, spc, &sctx, via, &v, fid, &ctx, 0);
        }
        for (fr0, spc, sctx, via, r, dep) in
            self.argwatch_up.get(&callee).cloned().unwrap_or_default()
        {
            let v = ctx.regs[usize::from(r)].clone();
            self.arg_resolve(fr0, spc, &sctx, via, &v, fid, &ctx, dep);
        }
        for w in self.ptrwatch.get(&callee).cloned().unwrap_or_default() {
            self.ptr_caller(&w, callee, fid, &ctx, retpc);
        }
        let n = self.rets.get(&callee).map_or(0, Vec::len);
        let p = self.pending[&callee].len() - 1;
        for s in 0..n {
            self.resume(callee, p, s);
        }
    }

    fn subst(&self, v: &Val, ctx: &State, retpc: u64) -> Val {
        let aw = self.arch.aw();
        let m = self.mask();
        match v {
            Val::K(_) | Val::S(_) | Val::Top => v.clone(),
            Val::In(r, o) => val::bin(
                relift_ir::BinOp::Add,
                &ctx.regs[usize::from(*r)],
                &Val::K(*o),
                aw,
                [false; 2],
                aw,
            ),
            Val::Sp(o) => {
                let sp = &ctx.regs[usize::from(self.arch.sp())];
                match sp {
                    Val::Sp(c) => Val::Sp(c.wrapping_add(*o) & m),
                    Val::K(c) => Val::K(c.wrapping_add(*o) & m),
                    _ => Val::Top,
                }
            }
            Val::Ret(o) => Val::K((retpc as u32).wrapping_add(*o) & m),
            Val::Arg(o, n) => {
                let sp = &ctx.regs[usize::from(self.arch.sp())];
                let a = match sp {
                    Val::Sp(c) => Val::Sp(c.wrapping_add(*o) & m),
                    Val::K(c) => Val::K(c.wrapping_add(*o) & m),
                    _ => return Val::Top,
                };
                let mut sink = NoMem;
                eval_load(self.arch, ctx, &a, *n, &mut sink)
            }
            Val::Ram(..)
            | Val::Fld(..)
            | Val::RTab(..)
            | Val::Tab(_)
            | Val::STab(..)
            | Val::RamOff(..)
            | Val::Deref(..) => v.clone(),
            Val::ArgOff(o, k) => val::bin(
                relift_ir::BinOp::Add,
                &self.subst(&Val::Arg(*o, (aw / 8) as u8), ctx, retpc),
                &Val::K(*k),
                aw,
                [false; 2],
                aw,
            ),
            Val::Idx(..)
            | Val::Unk(_)
            | Val::Mul(_)
            | Val::Ld(..)
            | Val::ALd(..)
            | Val::SpIdx(_)
            | Val::AIdx(_) => Val::Top,
            Val::RStr(..) | Val::Stk(..) => v.clone(),
            Val::Part(x, lo, b) => val::part(&self.subst(x, ctx, retpc), *lo, *b, aw),
            Val::Cat(h, l, lb) => val::concat(
                &self.subst(h, ctx, retpc),
                &self.subst(l, ctx, retpc),
                u32::from(*lb),
                aw,
                aw,
            ),
        }
    }

    fn resume(&mut self, callee: Fid, p: usize, s: usize) {
        let (caller, site, retpc, cctx) = {
            let pe = &self.pending[&callee][p];
            (pe.caller, pe.site, pe.retpc, pe.ctx.clone())
        };
        let (target, sstate) = {
            let su = &self.rets[&callee][s];
            (su.target.clone(), su.state.clone())
        };
        let regs: Vec<Val> = sstate
            .regs
            .iter()
            .map(|v| self.subst(v, &cctx, retpc))
            .collect();
        let m = self.mask();
        let mut mem: BTreeMap<Loc, Val> = BTreeMap::new();
        let sp_new = regs[usize::from(self.arch.sp())].clone();
        let mut kept = cctx.mem.clone();
        clobber(&mut kept, escapes(&cctx, self.arch.sp()));
        if let (Val::Sp(c), Val::Sp(n)) = (&cctx.regs[usize::from(self.arch.sp())], &sp_new) {
            for (l, v) in &kept {
                if let Loc::Sp(o) = l
                    && (o.wrapping_sub(*n) & m) < 0x8000
                {
                    mem.insert(*l, v.clone());
                }
            }
            for (l, v) in &sstate.mem {
                match l {
                    Loc::Sp(o) if (*o & m) < 0x8000 => {
                        mem.insert(Loc::Sp(c.wrapping_add(*o) & m), self.subst(v, &cctx, retpc));
                    }
                    Loc::Abs(_) => {
                        mem.insert(*l, self.subst(v, &cctx, retpc));
                    }
                    Loc::Sp(_) => {}
                }
            }
        } else {
            for (l, v) in &sstate.mem {
                if let Loc::Abs(_) = l {
                    mem.insert(*l, self.subst(v, &cctx, retpc));
                }
            }
        }
        let mut st = State {
            regs,
            mem,
            facts: Facts::default(),
        };
        self.apply_outs(callee, caller, &cctx, retpc, &mut st);
        if let Some(call) = self.indirect.get(&site)
            && call.how.contains("bounded")
            && !call.missing_return_path()
            && call.proven.contains(&self.frames[callee].entry)
        {
            for (&slot, expr) in &cctx.facts.regs {
                if self.arch.preserves(self.frames[callee].entry, slot) {
                    st.facts.regs.insert(slot, expr.clone());
                }
            }
            if !st.facts.regs.is_empty() {
                st.facts.cons.clone_from(&cctx.facts.cons);
            }
        }
        if target == Val::Ret(0) {
            self.evidence.resume(callee, site, retpc, false);
            self.push(caller, retpc, st);
            return;
        }
        let t = self.subst(&target, &cctx, retpc);
        match t {
            Val::K(k) => {
                self.evidence.resume(
                    callee,
                    site,
                    u64::from(k),
                    matches!(target, Val::Arg(..) | Val::ArgOff(..)),
                );
                self.site(site, "jump", "return-moved").targets.insert(k);
                if self.arch.code(k) {
                    self.labels.insert(u64::from(k));
                    self.push(caller, u64::from(k), st);
                }
            }
            Val::Ret(_) | Val::Arg(..) => self.ret(caller, st, t),
            other => {
                self.site(site, "jump", "return-moved");
                self.resolve(caller, site, st, Via::Jump, &other);
            }
        }
    }

    /// Applies the writes `callee` makes through its pointer arguments to
    /// the caller's state after the call: into the caller's own stack
    /// (an out-parameter), RAM, or on up as a write through the caller's
    /// own pointer argument.
    fn apply_outs(&mut self, callee: Fid, caller: Fid, cctx: &State, retpc: u64, st: &mut State) {
        let aw = self.arch.aw();
        let m = self.mask();
        let outs = self
            .outs
            .get(&self.frames[callee].entry)
            .cloned()
            .unwrap_or_default();
        for ((ptr, off, n), v) in outs {
            let pv = self.subst(&ptr, cctx, retpc);
            let x = self.subst(&v, cctx, retpc);
            match pv {
                Val::Sp(o) if off == ANY => {
                    let pwb = aw / 8;
                    if n as u32 == pwb {
                        self.ramstore(Key::Stk(self.frames[caller].entry, o, n), &x);
                    }
                    let mut k = o;
                    while (k as i32) < 0 && k.wrapping_add(pwb) != 0 {
                        let cur: Option<Vec<Val>> = (0..pwb)
                            .map(|b| st.mem.get(&Loc::Sp(k.wrapping_add(b) & m)).cloned())
                            .collect();
                        let linkage = cur.as_ref().is_some_and(|b| {
                            matches!(&b[0], Val::Part(w, ..) if matches!(**w, Val::Ret(_) | Val::In(..)))
                        });
                        if linkage {
                            break;
                        }
                        let nv = match cur {
                            Some(b) => {
                                let old = eval::join_bytes_pub(&b, self.arch.big(), aw);
                                old.join(&x)
                            }
                            None => x.clone(),
                        };
                        for b in 0..pwb {
                            let sh = if self.arch.big() {
                                8 * (pwb - 1 - b)
                            } else {
                                8 * b
                            };
                            st.mem.insert(
                                Loc::Sp(k.wrapping_add(b) & m),
                                val::extract(&nv, sh as u8, 8, aw),
                            );
                        }
                        k = k.wrapping_add(pwb) & m;
                    }
                }
                Val::Sp(o) => {
                    if u32::from(n) * 8 == aw {
                        self.ramstore(Key::Stk(self.frames[caller].entry, o, n), &x);
                    }
                    let a = o.wrapping_add(off) & m;
                    let b: Vec<Val> = (0..u32::from(n))
                        .map(|k| {
                            let sh = if self.arch.big() {
                                8 * (u32::from(n) - 1 - k)
                            } else {
                                8 * k
                            };
                            val::extract(&x, sh as u8, 8, aw)
                        })
                        .collect();
                    for (k, y) in b.into_iter().enumerate() {
                        st.mem.insert(Loc::Sp(a.wrapping_add(k as u32) & m), y);
                    }
                }
                Val::K(a) if off != ANY => {
                    if let Some(c) = self.arch.ram(a.wrapping_add(off)) {
                        self.ramstore(Key::Ram(c, n), &x);
                    }
                }
                Val::In(r, k) if self.arch.aligned(r) => {
                    let off = if off == ANY {
                        ANY
                    } else {
                        k.wrapping_add(off) & m
                    };
                    self.add_out(caller, (Val::In(r, 0), off, n), x);
                }
                Val::Arg(o, w) if u32::from(w) * 8 == aw => {
                    self.add_out(caller, (Val::Arg(o, w), off, n), x);
                }
                Val::ArgOff(o, k) => {
                    let off = if off == ANY {
                        ANY
                    } else {
                        k.wrapping_add(off) & m
                    };
                    self.add_out(caller, (Val::Arg(o, (aw / 8) as u8), off, n), x);
                }
                Val::AIdx(o) => {
                    self.add_out(caller, (Val::Arg(o, (aw / 8) as u8), ANY, n), x);
                }
                _ => {}
            }
        }
    }

    /// Records that frame `fid` writes `v` through one of its pointer
    /// arguments, and resumes its callers again with it.
    fn add_out(&mut self, fid: Fid, key: (Val, u32, u8), v: Val) {
        let entry = self.frames[fid].entry;
        let key = if key.1 == ANY {
            key
        } else {
            let offs = self
                .out_offsets
                .entry((entry, key.0.clone(), key.2))
                .or_default();
            if offs.contains(&key.1) || offs.len() < OUT_OFFSETS {
                offs.insert(key.1);
                key
            } else {
                (key.0, ANY, key.2)
            }
        };
        let n = self.out_updates.entry((entry, key.clone())).or_insert(0);
        *n += 1;
        let widen = *n > MAX_VISITS;
        let map = self.outs.entry(entry).or_default();
        let nv = match map.get(&key) {
            Some(old) if *old == v => return,
            Some(_) if widen => Val::Top,
            Some(old) => old.join(&v),
            None => v,
        };
        if map.get(&key) == Some(&nv) {
            return;
        }
        map.insert(key, nv);
        for f in self.by_entry.get(&entry).cloned().unwrap_or_default() {
            let n = self.rets.get(&f).map_or(0, Vec::len);
            let p = self.pending.get(&f).map_or(0, Vec::len);
            for pi in 0..p {
                for si in 0..n {
                    self.resume(f, pi, si);
                }
            }
        }
    }

    fn watch_ptr(&mut self, w: PtrWatch, of: Fid) {
        if w.depth > ARG_DEPTH {
            return;
        }
        self.ptrwatch.entry(of).or_default().push(w.clone());
        let pend: Vec<(Fid, State, u64)> = self
            .pending
            .get(&of)
            .map(|v| {
                v.iter()
                    .map(|p| (p.caller, p.ctx.clone(), p.retpc))
                    .collect()
            })
            .unwrap_or_default();
        for (cf, cctx, retpc) in pend {
            self.ptr_caller(&w, of, cf, &cctx, retpc);
        }
    }

    /// What one caller `cf` of `of` passes as the pointer of watch `w`.
    fn ptr_caller(&mut self, w: &PtrWatch, of: Fid, cf: Fid, cctx: &State, retpc: u64) {
        if !self.ptrseen.insert((of, w.ptr.clone(), w.off, cf, retpc)) {
            return;
        }
        let aw = self.arch.aw();
        let pw = (aw / 8) as u8;
        let m = self.mask();
        let pv = self.subst(&w.ptr, cctx, retpc);
        if let Some(bases) = pv.elems() {
            for b in bases {
                let a = b.wrapping_add(w.off) & m;
                if let Some(t) = self.arch.rom(a, pw) {
                    self.take_target(w.fid, w.pc, &w.ctx, w.via, t, None);
                } else if let Some(c) = self.arch.ram(a) {
                    self.watch_key(w.fid, w.pc, &w.ctx, w.via, Key::Ram(c, pw), "");
                }
            }
            return;
        }
        let up = |ptr: Val, off: u32| PtrWatch {
            ptr,
            off: off & m,
            depth: w.depth + 1,
            ..w.clone()
        };
        match pv {
            Val::In(r, k) if self.arch.aligned(r) => {
                self.watch_ptr(up(Val::In(r, 0), w.off.wrapping_add(k)), cf);
            }
            Val::Arg(o, n) if n == pw => self.watch_ptr(up(Val::Arg(o, n), w.off), cf),
            Val::ArgOff(o, k) => self.watch_ptr(up(Val::Arg(o, pw), w.off.wrapping_add(k)), cf),
            Val::Ram(..) | Val::Fld(..) | Val::RTab(..) | Val::Stk(..)
                if Key::of(&pv).is_some_and(|k| k.size() == pw) =>
            {
                let key = Key::of(&pv).expect("a cell");
                self.watch_deref(w.fid, w.pc, &w.ctx, w.via, key, w.off);
                self.watch_key(w.fid, w.pc, &w.ctx, w.via, Key::Fld(w.off, pw), "");
            }
            Val::Unk(k) => {
                self.watch_key(
                    w.fid,
                    w.pc,
                    &w.ctx,
                    w.via,
                    Key::Fld(k.wrapping_add(w.off) & m, pw),
                    "",
                );
            }
            Val::Idx(b, stride) if stride > 1 => {
                if let Some(c) = self.arch.ram(b.wrapping_add(w.off)) {
                    self.watch_records(w.fid, w.pc, &w.ctx, w.via, c, stride);
                }
            }
            _ => {}
        }
    }

    /// Watches the same field of each of a strided run of RAM records.
    fn watch_records(&mut self, fid: Fid, pc: u64, ctx: &State, via: Via, c: u32, stride: u32) {
        let pw = (self.arch.aw() / 8) as u8;
        for k in 0..RECORDS {
            let Some(a) = self.arch.ram(c.wrapping_add(k.wrapping_mul(stride))) else {
                break;
            };
            if a < c {
                break;
            }
            self.watch_key(fid, pc, ctx, via, Key::Ram(a, pw), "ram-records-");
        }
    }

    fn ret(&mut self, fid: Fid, mut st: State, target: Val) {
        self.evidence.returned(fid, self.cur_pc);
        st.facts = Facts::default();
        let list = self.rets.entry(fid).or_default();
        let idx = match list.iter().position(|s| s.target == target) {
            Some(i) => {
                list[i].updates += 1;
                let nc = list[i].state.meet(&st, list[i].updates > MAX_VISITS);
                if nc == list[i].state {
                    return;
                }
                list[i].state = nc;
                i
            }
            None => {
                list.push(Summary {
                    target,
                    state: st,
                    updates: 0,
                });
                list.len() - 1
            }
        };
        let n = self.pending.get(&fid).map_or(0, Vec::len);
        for p in 0..n {
            self.resume(fid, p, idx);
        }
    }

    fn site(&mut self, pc: u64, kind: &'static str, how: &str) -> &mut Site {
        let s = self.indirect.entry(pc).or_insert_with(|| Site {
            kind,
            ..Site::default()
        });
        s.how.insert(how.to_string());
        s
    }

    fn take_target(&mut self, fid: Fid, pc: u64, ctx: &State, via: Via, t: u32, how: Option<Key>) {
        let t = t & self.mask();
        if self.arch.aw() == 32 && t & 1 != 0 {
            self.site(pc, "jump", "odd-target-faults");
            return;
        }
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        let how = how.map_or_else(|| "direct".to_string(), |k| format!("via-{}", key_name(k)));
        self.site(pc, kind, &how).targets.insert(t);
        let dk = (fid, pc, t);
        if self.taken.contains(&dk) {
            if via == Via::Jump && self.arch.code(t) {
                self.push(fid, u64::from(t), ctx.clone());
            }
            return;
        }
        self.taken.insert(dk);
        if !self.arch.code(t) {
            self.ram_targets.insert((t, kind));
            return;
        }
        match via {
            Via::Call(ret) => self.call(fid, pc, t, ret, ctx.clone(), "icall"),
            Via::Jump => {
                self.add_frame(t, "ijmp", Rc::from(Vec::new()));
                self.labels.insert(u64::from(t));
                self.push(fid, u64::from(t), ctx.clone());
            }
        }
    }

    /// Resolves an indirect transfer through a table whose index the
    /// path's branch conditions bound: its target is a function of one
    /// unknown, and every value the conditions allow reads an entry that
    /// gives code. False when it is not one.
    fn bounded(
        &mut self,
        fid: Fid,
        pc: u64,
        ctx: &State,
        via: Via,
        tv: &Val,
        target: Option<&Expr>,
    ) -> bool {
        let how = match tv {
            Val::Tab(t) => format!("table{}", t.size),
            Val::STab(_, _, stride) => format!("record-table{stride}"),
            Val::Idx(b, 1) if self.arch.code(*b) => "branch-table".to_string(),
            Val::Top => "computed".to_string(),
            _ => return false,
        };
        let Some(target) = target else {
            return false;
        };
        let arch = self.arch;
        let m = self.mask();
        let lowest = std::cell::Cell::new(u32::MAX);
        let mut invalid = false;
        let rom = |a: u128, n: u8, big: bool| -> Option<u128> {
            let a = u32::try_from(a).ok()?;
            let mut v = 0u128;
            for i in 0..n {
                let p = a.checked_add(u32::from(i))?;
                if p > m {
                    return None;
                }
                let shift = if big { n - i - 1 } else { i };
                v |= u128::from(arch.immutable_byte(p)?) << (8 * shift);
            }
            lowest.set(lowest.get().min(a));
            Some(v)
        };
        let Some((ts, implicit)) = ctx
            .facts
            .checked_targets(target, &rom, arch.image_len(), |v| {
                let t = (v as u32) & m;
                let valid = t >= arch.low()
                    && (arch.aw() != 32 || t & 1 == 0)
                    && arch.code(t)
                    && arch.lift(u64::from(t)).is_some();
                invalid = !valid;
                valid.then_some(t)
            })
        else {
            if invalid && matches!(tv, Val::Tab(_) | Val::STab(..)) {
                let kind = match via {
                    Via::Call(_) => "call",
                    Via::Jump => "jump",
                };
                self.site(pc, kind, "invalid-table-target");
            }
            return false;
        };
        let mut seeds = ts.clone();
        if implicit {
            let Val::Tab(table) = tv else {
                return false;
            };
            if lowest.get() == u32::MAX {
                return false;
            }
            seeds.extend(self.enum_table(*table).iter().copied());
        }
        if lowest.get() != u32::MAX {
            self.tab_bases.insert(lowest.get());
        }
        if let Via::Call(ret) = via {
            self.open_calls.push((fid, pc, ret, ctx.clone()));
        }
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        let d = self.site(pc, kind, &how);
        d.proven.extend(&ts);
        if !d.how.contains("unproven-table") {
            d.how.insert("bounded".into());
        }
        let mut next = ctx.clone();
        if matches!(via, Via::Call(_)) {
            next.facts
                .regs
                .retain(|slot, _| ts.iter().all(|&entry| arch.preserves(entry, *slot)));
        }
        for t in seeds {
            self.take_target(fid, pc, &next, via, t, None);
        }
        true
    }

    fn resolve(&mut self, fid: Fid, pc: u64, ctx: State, via: Via, tv: &Val) {
        if let Via::Call(ret) = via {
            self.open_calls.push((fid, pc, ret, ctx.clone()));
        }
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        match tv {
            Val::K(t) => {
                let v = *t & self.mask();
                self.take_target(fid, pc, &ctx, via, *t, None);
                let site = self.site(pc, kind, "direct");
                if site.targets.contains(&v) {
                    site.proven.insert(v);
                }
            }
            Val::S(s) => {
                self.site(pc, kind, "value-set");
                for t in s.iter() {
                    self.take_target(fid, pc, &ctx, via, *t, None);
                }
            }
            Val::Ret(_) | Val::Arg(..) if via == Via::Jump => self.ret(fid, ctx, tv.clone()),
            Val::Tab(t) => {
                let ts = self.enum_table(*t);
                let d = self.site(pc, kind, &format!("table{}", t.size));
                d.how.insert("unproven-table".into());
                d.how.remove("bounded");
                if ts.is_empty() {
                    d.how.insert("empty-table".into());
                }
                for x in ts.iter() {
                    self.take_target(fid, pc, &ctx, via, *x, None);
                }
            }
            Val::STab(b, s, stride) => {
                let ts = self.enum_stab(*b, *s, *stride);
                let d = self.site(pc, kind, &format!("record-table{stride}"));
                d.how.insert("unproven-table".into());
                d.how.remove("bounded");
                if ts.is_empty() {
                    d.how.insert("empty-table".into());
                }
                for x in ts.iter() {
                    self.take_target(fid, pc, &ctx, via, *x, None);
                }
            }
            Val::Idx(b, 1) if self.arch.code(*b) => {
                let ts = self.enum_branch_table(*b);
                let d = self.site(pc, kind, "branch-table");
                d.how.insert("unproven-table".into());
                d.how.remove("bounded");
                if ts.is_empty() {
                    d.how.insert("empty-branch-table".into());
                }
                for x in ts.iter() {
                    self.take_target(fid, pc, &ctx, via, *x, None);
                }
            }
            Val::Ram(..) | Val::Fld(..) | Val::RTab(..) => {
                let key = Key::of(tv).expect("a cell");
                if u32::from(key.size()) * 8 != self.arch.aw() {
                    self.site(pc, kind, &format!("narrow-{}", key_name(key)));
                    return;
                }
                self.watch_key(fid, pc, &ctx, via, key, "");
            }
            Val::Deref(c, o, n) if u32::from(*n) * 8 == self.arch.aw() => {
                self.watch_deref(fid, pc, &ctx, via, Key::Ram(*c, *n), *o);
                self.watch_key(fid, pc, &ctx, via, Key::Fld(*o, *n), "");
            }
            Val::RStr(c, stride, n) if u32::from(*n) * 8 == self.arch.aw() => {
                self.watch_records(fid, pc, &ctx, via, *c, *stride);
            }
            Val::Ld(_, off, n) | Val::ALd(_, off, n) if u32::from(*n) * 8 == self.arch.aw() => {
                let ptr = match tv {
                    Val::Ld(r, ..) => Val::In(*r, 0),
                    Val::ALd(o, ..) => Val::Arg(*o, *n),
                    _ => Val::Top,
                };
                self.site(pc, kind, "argument-pointer")
                    .how
                    .insert("unproven-writes".into());
                self.watch_ptr(
                    PtrWatch {
                        fid,
                        pc,
                        ctx: ctx.clone(),
                        via,
                        ptr,
                        off: *off,
                        depth: 0,
                    },
                    fid,
                );
            }
            Val::In(r, 0) => {
                self.site(pc, kind, "argument")
                    .how
                    .insert("unproven-writes".into());
                self.argwatch
                    .entry(fid)
                    .or_default()
                    .push((pc, ctx.clone(), via, u16::from(*r)));
                let pend: Vec<(Fid, State)> = self
                    .pending
                    .get(&fid)
                    .map(|v| v.iter().map(|p| (p.caller, p.ctx.clone())).collect())
                    .unwrap_or_default();
                for (cf, cctx) in pend {
                    let v = cctx.regs[usize::from(*r)].clone();
                    self.arg_resolve(fid, pc, &ctx, via, &v, cf, &cctx, 0);
                }
            }
            Val::Top => {
                self.site(pc, kind, "unknown");
            }
            other => {
                self.site(pc, kind, &format!("symbol-{}", sym_name(other)));
            }
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn arg_resolve(
        &mut self,
        fid: Fid,
        pc: u64,
        ctx: &State,
        via: Via,
        v: &Val,
        cf: Fid,
        _cctx: &State,
        depth: u8,
    ) {
        if let Some(e) = v.elems() {
            for x in e {
                self.take_target(fid, pc, ctx, via, x, None);
            }
            return;
        }
        match v {
            Val::In(r, 0) if depth < ARG_DEPTH => {
                let key = (cf, u16::from(*r), fid, pc);
                if self.argseen.contains(&key) {
                    return;
                }
                self.argseen.insert(key);
                self.argwatch_up.entry(cf).or_default().push((
                    fid,
                    pc,
                    ctx.clone(),
                    via,
                    u16::from(*r),
                    depth + 1,
                ));
                let pend: Vec<(Fid, State)> = self
                    .pending
                    .get(&cf)
                    .map(|v| v.iter().map(|p| (p.caller, p.ctx.clone())).collect())
                    .unwrap_or_default();
                for (cf2, cctx2) in pend {
                    let v2 = cctx2.regs[usize::from(*r)].clone();
                    self.arg_resolve(fid, pc, ctx, via, &v2, cf2, &cctx2, depth + 1);
                }
            }
            Val::Ram(..) | Val::Fld(..) | Val::RTab(..) => {
                let key = Key::of(v).expect("a cell");
                if u32::from(key.size()) * 8 == self.arch.aw() {
                    self.watch_key(fid, pc, ctx, via, key, "argument-");
                }
            }
            Val::Tab(t) => {
                let ts = self.enum_table(*t);
                for x in ts.iter() {
                    self.take_target(fid, pc, ctx, via, *x, None);
                }
            }
            Val::Deref(c, o, n) if u32::from(*n) * 8 == self.arch.aw() => {
                self.watch_deref(fid, pc, ctx, via, Key::Ram(*c, *n), *o);
            }
            _ => {}
        }
    }

    fn deref(&self, v: u32, off: u32) -> Option<u32> {
        self.arch.rom(
            v.wrapping_add(off) & self.mask(),
            (self.arch.aw() / 8) as u8,
        )
    }

    fn watch_deref(&mut self, fid: Fid, pc: u64, ctx: &State, via: Via, key: Key, off: u32) {
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        self.site(pc, kind, "ram-record")
            .how
            .insert("unproven-writes".into());
        let w = Watch {
            fid,
            pc,
            ctx: ctx.clone(),
            via,
        };
        let list = self.dwatch.entry(key).or_default();
        if list
            .iter()
            .any(|(o, x)| *o == off && x.fid == fid && x.pc == pc && x.ctx == w.ctx)
        {
            return;
        }
        list.push((off, w));
        for v in self.stores.get(&key).cloned().unwrap_or_default() {
            self.deref_target(fid, pc, ctx, via, key, v, off);
        }
    }

    /// The target of a call through the `off` bytes of what RAM cell
    /// `cell` points at, when it holds `v`: a ROM record's code pointer,
    /// or the RAM cell of a RAM object's field, which is watched in turn.
    #[allow(clippy::too_many_arguments)]
    fn deref_target(
        &mut self,
        fid: Fid,
        pc: u64,
        ctx: &State,
        via: Via,
        cell: Key,
        v: u32,
        off: u32,
    ) {
        let pw = (self.arch.aw() / 8) as u8;
        if let Some(t) = self.deref(v, off) {
            if self.is_code_ptr(t) {
                let how = match cell {
                    Key::Ram(c, _) => Key::Ram(c, 0),
                    k => k,
                };
                self.take_target(fid, pc, ctx, via, t, Some(how));
            }
        } else if let Some(c) = self.arch.ram(v.wrapping_add(off)) {
            let index = self.watch_key(fid, pc, ctx, via, Key::Ram(c, pw), "ram-object-");
            if pw == 4 {
                let mut fresh = false;
                for part in self.parts(c).into_iter().flatten() {
                    fresh |= self.straddles.entry(part).or_default().insert((c, index));
                }
                if fresh {
                    self.wake_straddled(c, index, None);
                }
            }
        }
    }

    fn parts(&self, c: u32) -> [Option<Key>; 4] {
        let prev = self.arch.ram(c.wrapping_sub(2));
        let next = self.arch.ram(c.wrapping_add(2));
        let first = [prev.map(|a| Key::Ram(a, 4)), Some(Key::Ram(c, 2))];
        let second = [next.map(|a| Key::Ram(a, 4)), next.map(|a| Key::Ram(a, 2))];
        let [hi, lo] = if self.arch.big() {
            [first, second]
        } else {
            [second, first]
        };
        [hi[0], hi[1], lo[0], lo[1]]
    }

    /// A late reader joins all recorded halves. A late store joins just
    /// its new half with the opposite halves already recorded.
    fn wake_straddled(&mut self, c: u32, index: usize, change: Option<(Key, u32)>) {
        let [upper, high, lower, low] = self.parts(c);
        let halves = |long: Option<Key>, word: Option<Key>, shift: u32| {
            let extract = |v: u32| (v >> shift) & 0xFFFF;
            match change {
                Some((k, v)) if Some(k) == long => vec![extract(v)],
                Some((k, v)) if Some(k) == word => vec![v],
                _ => {
                    let get = |key: Option<Key>| {
                        key.and_then(|k| self.stores.get(&k))
                            .into_iter()
                            .flatten()
                            .copied()
                    };
                    get(long).map(extract).chain(get(word)).collect()
                }
            }
        };
        let hi = halves(upper, high, 0);
        let lo = halves(lower, low, 16);
        if hi.is_empty() || lo.is_empty() {
            return;
        }
        let w = self.watch[&Key::Ram(c, 4)][index].clone();
        for h in hi {
            for l in &lo {
                let t = h << 16 | l;
                if self.is_code_ptr(t) {
                    self.take_target(w.fid, w.pc, &w.ctx, w.via, t, Some(Key::Ram(c, 0)));
                }
            }
        }
    }

    fn watch_key(
        &mut self,
        fid: Fid,
        pc: u64,
        ctx: &State,
        via: Via,
        key: Key,
        pre: &str,
    ) -> usize {
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        self.site(pc, kind, &format!("{pre}{}", key_name(key)))
            .how
            .insert("unproven-writes".into());
        let w = Watch {
            fid,
            pc,
            ctx: ctx.clone(),
            via,
        };
        let list = self.watch.entry(key).or_default();
        if let Some(index) = list
            .iter()
            .position(|x| x.fid == fid && x.pc == pc && x.ctx == w.ctx)
        {
            return index;
        }
        let index = list.len();
        list.push(w);
        for v in self.stores.get(&key).cloned().unwrap_or_default() {
            if self.is_code_ptr(v) || self.arch.ram(v).is_some() {
                self.take_target(fid, pc, ctx, via, v & self.mask(), Some(key));
            }
        }
        index
    }

    fn ramstore(&mut self, key: Key, v: &Val) {
        let aw = self.arch.aw();
        match v {
            Val::Ld(r, off, 4) if key.size() == 4 => {
                self.add_argstore(self.cur_fid, (key, ArgSrc::Load(u16::from(*r), *off)), 0);
            }
            Val::In(r, 0) if u32::from(key.size()) * 8 == aw => {
                self.add_argstore(self.cur_fid, (key, ArgSrc::Reg(u16::from(*r))), 0);
            }
            Val::Arg(o, n) if *n == key.size() && u32::from(*n) * 8 == aw => {
                self.add_argstore(self.cur_fid, (key, ArgSrc::Stack(*o)), 0);
            }
            Val::Tab(t) if u32::from(t.size) * 8 == aw && u32::from(key.size()) * 8 == aw => {
                for x in self.enum_table(*t).iter() {
                    self.ramstore(key, &Val::K(*x));
                }
            }
            Val::STab(b, s, st) if u32::from(*s) * 8 == aw && u32::from(key.size()) * 8 == aw => {
                for x in self.enum_stab(*b, *s, *st).iter() {
                    self.ramstore(key, &Val::K(*x));
                }
            }
            Val::S(s) => {
                for x in s.iter() {
                    self.ramstore(key, &Val::K(*x));
                }
            }
            Val::Idx(b, st)
                if *st > 1 && u32::from(key.size()) * 8 == aw && self.arch.ram(*b).is_some() =>
            {
                for k in 0..RECORDS {
                    let x = b.wrapping_add(k.wrapping_mul(*st)) & self.mask();
                    if self.arch.ram(x).is_none() {
                        break;
                    }
                    self.ramstore(key, &Val::K(x));
                }
            }
            Val::Ram(..) | Val::Fld(..) | Val::RTab(..) | Val::Stk(..)
                if Key::of(v).is_some_and(|k| k.size() == key.size()) =>
            {
                let src = Key::of(v).expect("a cell");
                if src != key && self.copies.entry(src).or_default().insert(key) {
                    for x in self.stores.get(&src).cloned().unwrap_or_default() {
                        self.ramstore(key, &Val::K(x));
                    }
                }
            }
            Val::Deref(c, o, n) if *n == key.size() && u32::from(*n) * 8 == aw => {
                if self.dstores.entry(*c).or_default().insert((*o, key)) {
                    let src = Key::Ram(*c, *n);
                    for v in self.stores.get(&src).cloned().unwrap_or_default() {
                        if let Some(x) = self.deref(v, *o) {
                            self.ramstore(key, &Val::K(x));
                        }
                    }
                }
            }
            Val::K(x) => {
                let x = *x & val::mask(u32::from(key.size()) * 8);
                let set = self.stores.entry(key).or_default();
                if set.contains(&x) || set.len() >= STORE_CAP {
                    return;
                }
                set.insert(x);
                if let Some(readers) = self.straddles.get(&key).cloned() {
                    for (cell, index) in readers {
                        self.wake_straddled(cell, index, Some((key, x)));
                    }
                }
                if self.is_code_ptr(x) || self.arch.ram(x).is_some() {
                    for w in self.watch.get(&key).cloned().unwrap_or_default() {
                        self.take_target(w.fid, w.pc, &w.ctx, w.via, x & self.mask(), Some(key));
                    }
                }
                for dest in self.copies.get(&key).cloned().unwrap_or_default() {
                    self.ramstore(dest, &Val::K(x));
                }
                if u32::from(key.size()) * 8 == aw {
                    for (o, w) in self.dwatch.get(&key).cloned().unwrap_or_default() {
                        self.deref_target(w.fid, w.pc, &w.ctx, w.via, key, x, o);
                    }
                }
                if let Key::Ram(c, n) = key
                    && u32::from(n) * 8 == aw
                {
                    for (o, dest) in self.dstores.get(&c).cloned().unwrap_or_default() {
                        if let Some(v) = self.deref(x, o) {
                            self.ramstore(dest, &Val::K(v));
                        }
                    }
                }
            }
            _ => {}
        }
    }

    fn add_argstore(&mut self, fid: Fid, ent: (Key, ArgSrc), depth: u8) {
        if depth > ARG_DEPTH {
            return;
        }
        if !self.argstores.entry(fid).or_default().insert(ent) {
            return;
        }
        let pend: Vec<(Fid, State)> = self
            .pending
            .get(&fid)
            .map(|v| v.iter().map(|p| (p.caller, p.ctx.clone())).collect())
            .unwrap_or_default();
        for (cf, cctx) in pend {
            self.apply_argstore(ent, &cctx, Some(cf), depth);
        }
    }

    fn apply_argstore(&mut self, ent: (Key, ArgSrc), cctx: &State, cf: Option<Fid>, depth: u8) {
        let (key, src) = ent;
        let aw = self.arch.aw();
        let v = match src {
            ArgSrc::Load(n, _) | ArgSrc::Reg(n) => cctx.regs[usize::from(n)].clone(),
            ArgSrc::Stack(o) => {
                let sp = &cctx.regs[usize::from(self.arch.sp())];
                let a = val::bin(relift_ir::BinOp::Add, sp, &Val::K(o), aw, [false; 2], aw);
                let mut sink = NoMem;
                eval_load(self.arch, cctx, &a, (aw / 8) as u8, &mut sink)
            }
        };
        if let ArgSrc::Load(_, k) = src {
            if let (Some(cf), Val::In(r, o)) = (cf, &v)
                && self.arch.aligned(*r)
            {
                self.add_argstore(
                    cf,
                    (key, ArgSrc::Load(u16::from(*r), k.wrapping_add(*o))),
                    depth + 1,
                );
                return;
            }
            for base in v.elems().unwrap_or_default() {
                let a = base.wrapping_add(k) & self.mask();
                if let Some(x) = self.arch.rom(a, 4) {
                    self.ramstore(key, &Val::K(x));
                }
            }
            return;
        }
        match (cf, &v) {
            (Some(cf), Val::In(r, 0)) => {
                self.add_argstore(cf, (key, ArgSrc::Reg(u16::from(*r))), depth + 1);
            }
            (Some(cf), Val::Arg(o, n)) if u32::from(*n) * 8 == aw => {
                self.add_argstore(cf, (key, ArgSrc::Stack(*o)), depth + 1);
            }
            (_, Val::In(..) | Val::Arg(..)) => {}
            _ => self.ramstore(key, &v),
        }
    }

    pub fn is_code_ptr(&self, v: u32) -> bool {
        let m = self.mask();
        if v & !m != 0 && self.arch.aw() == 32 {
            return false;
        }
        let v = v & m;
        self.arch.code(v)
            && v >= self.arch.low()
            && (self.arch.aw() != 32 || v & 1 == 0)
            && self.arch.lift(u64::from(v)).is_some()
    }

    fn plausible(&self, v: u32) -> bool {
        let mut pc = u64::from(v);
        for _ in 0..64 {
            let Some(i) = self.arch.lift(pc) else {
                return false;
            };
            match i.kind {
                Kind::Bad => return false,
                Kind::Ret | Kind::Jmp | Kind::Bra => return true,
                Kind::Plain => {}
            }
            pc += u64::from(i.len);
        }
        false
    }

    fn next_dataref(&self, base: u32) -> Option<u32> {
        let k = self.datarefs.partition_point(|x| *x <= base);
        self.datarefs.get(k).copied()
    }

    fn enum_table(&mut self, t: Tab) -> Rc<[u32]> {
        if !self.arch.guess_tables() {
            return Rc::from([]);
        }
        let key = (0u8, t.base, t.size, t.add);
        if let Some(x) = self.tables.get(&key) {
            return x.clone();
        }
        self.tab_bases.insert(t.base);
        let m = self.mask();
        let aw = self.arch.aw();
        let mut out = Vec::new();
        let mut p = t.base;
        let mut lim = u32::MAX;
        if let Some(n) = self.next_dataref(t.base) {
            lim = n;
        }
        let mut sign: Option<bool> = None;
        let mut seen: BTreeSet<u32> = BTreeSet::new();
        let size = u32::from(t.size);
        loop {
            if p >= lim || size == 0 || p.checked_add(size).is_none() {
                break;
            }
            let Some(w) = self.arch.rom(p, t.size) else {
                break;
            };
            let target;
            if size * 8 < aw {
                let o = if t.signed {
                    val::ext(relift_ir::ExtKind::Sign, &Val::K(w), size * 8, aw, aw)
                        .k()
                        .unwrap_or(w)
                } else {
                    w
                };
                target = t.add.wrapping_add(o) & m;
                if t.signed {
                    let pos = (o as i32) >= 0 || aw == 16;
                    match sign {
                        None => sign = Some(pos),
                        Some(s)
                            if s != pos && !(seen.contains(&target) || self.plausible(target)) =>
                        {
                            break;
                        }
                        Some(_) => {}
                    }
                }
            } else {
                if aw == 32 && w >> 24 != 0 {
                    if p == t.base {
                        p += size;
                        continue;
                    }
                    break;
                }
                target = t.add.wrapping_add(w) & m;
            }
            let bad = (t.base <= target && target < p + size)
                || (!self.is_code_ptr(target) && self.arch.ram(target).is_none());
            if bad && p == t.base {
                p += size;
                sign = None;
                continue;
            }
            if bad {
                break;
            }
            out.push(target);
            seen.insert(target);
            if t.base <= target && target < lim && target > p {
                lim = target;
            }
            p += size;
        }
        let out: Rc<[u32]> = Rc::from(out);
        self.tables.insert(key, out.clone());
        out
    }

    fn enum_stab(&mut self, base: u32, size: u8, stride: u32) -> Rc<[u32]> {
        if !self.arch.guess_tables() {
            return Rc::from([]);
        }
        let key = (1u8, base, size, stride);
        if let Some(x) = self.tables.get(&key) {
            return x.clone();
        }
        self.tab_bases.insert(base);
        let mut out = Vec::new();
        if u32::from(size) * 8 == self.arch.aw() && stride != 0 {
            for (k, p) in (base..=u32::MAX).step_by(stride as usize).enumerate() {
                let Some(w) = self.arch.rom(p, size) else {
                    break;
                };
                let t = w & self.mask();
                let hi = self.arch.aw() == 32 && w >> 24 != 0;
                let ok = !hi
                    && (self.arch.ram(t).is_some() || (self.is_code_ptr(t) && self.plausible(t)));
                if !ok {
                    if k == 0 {
                        continue;
                    }
                    break;
                }
                out.push(t);
            }
        }
        let out: Rc<[u32]> = Rc::from(out);
        self.tables.insert(key, out.clone());
        out
    }

    fn enum_branch_table(&mut self, base: u32) -> Rc<[u32]> {
        if !self.arch.guess_tables() {
            return Rc::from([]);
        }
        let key = (2u8, base, 0, 0);
        if let Some(x) = self.tables.get(&key) {
            return x.clone();
        }
        let mut out = Vec::new();
        if let Some(i0) = self.arch.lift(u64::from(base)) {
            let stride = u32::from(i0.len);
            let want_branch = matches!(i0.kind, Kind::Bra | Kind::Jmp);
            for p in (base..=u32::MAX).step_by(stride.max(1) as usize) {
                let Some(i) = self.arch.lift(u64::from(p)) else {
                    break;
                };
                if stride == 0 || u32::from(i.len) != stride {
                    break;
                }
                let ok = if want_branch {
                    matches!(i.kind, Kind::Bra | Kind::Jmp)
                } else {
                    i.kind == Kind::Plain
                };
                if !ok {
                    break;
                }
                out.push(p);
            }
        }
        let out: Rc<[u32]> = Rc::from(out);
        self.tables.insert(key, out.clone());
        out
    }

    /// Adds the roots: `(address, kind)`.
    pub fn root(&mut self, t: u32, kind: &str) {
        if self.is_code_ptr(t) || (self.arch.low() == 0 && self.arch.lift(u64::from(t)).is_some()) {
            self.add_frame(t, kind, Rc::from(Vec::new()));
        }
    }

    /// The ROM addresses this walk read as data, for the next round.
    pub fn datarefs(&self) -> Vec<u32> {
        let mut r: BTreeSet<u32> = self.new_refs.clone();
        r.extend(self.tab_bases.iter().copied());
        r.into_iter().collect()
    }

    fn record(&mut self, a: u32, size: u8, write: bool, v: Option<&Val>) {
        let a = a & self.mask();
        if a >= self.io_lo
            && let Some(pc) = self.arch.insn_addr(self.cur_pc)
        {
            self.accesses.insert(Access {
                pc,
                addr: a,
                size,
                write,
                value: v.and_then(Val::k),
            });
        }
        if write
            && a <= self.watch_hi
            && a.wrapping_add(u32::from(size)) > self.watch_lo
            && let Some(pc) = self.arch.insn_addr(self.cur_pc)
        {
            self.writers.entry(pc).or_default().insert(self.cur_fid);
        }
    }
}

impl Mem for Engine<'_> {
    fn seed(&mut self, index: usize, source: u8) {
        self.evidence.load(self.cur_pc, index, source);
    }
    fn load(&mut self, addr: &Val, size: u8) -> Val {
        let arch = self.arch;
        match addr {
            Val::K(a) => {
                let a = *a & self.mask();
                if let Some(v) = arch.rom(a, size) {
                    if !arch.code(a) || arch.aw() == 32 {
                        self.new_refs.insert(a);
                    }
                    return Val::K(v);
                }
                if let Some(c) = arch.ram(a) {
                    return Val::Ram(c, size);
                }
                self.record(a, size, false, None);
                Val::Top
            }
            Val::S(s) => {
                let cells: Option<Vec<u32>> = s.iter().map(|a| arch.ram(*a)).collect();
                if let Some(mut cells) = cells
                    && u32::from(size) * 8 == arch.aw()
                {
                    cells.sort_unstable();
                    let lo = cells[0];
                    let stride = cells.iter().fold(0, |g, c| gcd(g, c - lo));
                    if stride > 1 {
                        return Val::RStr(lo, stride, size);
                    }
                }
                let mut out = Vec::new();
                for a in s.iter() {
                    match arch.rom(*a & self.mask(), size) {
                        Some(v) => out.push(v),
                        None => return Val::Top,
                    }
                }
                Val::of(out)
            }
            Val::Idx(b, stride) => {
                let b = *b & self.mask();
                if arch.rom(b, size).is_some() || arch.code(b) {
                    if *stride == 1 || *stride == u32::from(size) {
                        Val::Tab(Tab {
                            base: b,
                            size,
                            signed: false,
                            add: 0,
                        })
                    } else {
                        Val::STab(b, size, *stride)
                    }
                } else if let Some(c) = arch.ram(b) {
                    if *stride > 1 {
                        Val::RStr(c, *stride, size)
                    } else {
                        Val::RTab(c, size)
                    }
                } else {
                    self.record(b, size, false, None);
                    Val::Top
                }
            }
            Val::Unk(o) => Val::Fld(*o, size),
            Val::RamOff(c, o) => Val::Deref(*c, *o, size),
            Val::SpIdx(x) if u32::from(size) * 8 == arch.aw() => {
                Val::Stk(self.frames[self.cur_fid].entry, *x, size)
            }
            Val::In(r, o) if arch.aligned(*r) => Val::Ld(*r, *o, size),
            Val::Arg(o, n) if u32::from(*n) * 8 == arch.aw() => Val::ALd(*o, 0, size),
            Val::ArgOff(o, k) => Val::ALd(*o, *k, size),
            _ => Val::Top,
        }
    }

    fn store(&mut self, addr: &Val, size: u8, v: &Val) {
        let arch = self.arch;
        match addr {
            Val::K(a) => {
                let a = *a & self.mask();
                if let Some(c) = arch.ram(a) {
                    self.ramstore(Key::Ram(c, size), v);
                    if size == 1
                        && !arch.big()
                        && let Some(x) = v.k()
                    {
                        if let Some((pc, la, lv)) = self.last_byte
                            && pc == self.cur_pc
                        {
                            if la.wrapping_add(1) == c {
                                self.ramstore(Key::Ram(la, 2), &Val::K(lv | x << 8));
                            } else if c.wrapping_add(1) == la {
                                self.ramstore(Key::Ram(c, 2), &Val::K(x | lv << 8));
                            }
                        }
                        self.last_byte = Some((self.cur_pc, c, x));
                    }
                }
                self.record(a, size, true, Some(v));
            }
            Val::S(s) => {
                for a in s.iter() {
                    if let Some(c) = arch.ram(*a) {
                        self.ramstore(Key::Ram(c, size), v);
                    }
                    self.record(*a, size, true, None);
                }
            }
            Val::Unk(o) | Val::RamOff(_, o) => self.ramstore(Key::Fld(*o, size), v),
            Val::Arg(o, n) if u32::from(*n) * 8 == arch.aw() => {
                self.add_out(self.cur_fid, (Val::Arg(*o, *n), 0, size), v.clone());
            }
            Val::ArgOff(o, k) => {
                let pw = (arch.aw() / 8) as u8;
                self.add_out(self.cur_fid, (Val::Arg(*o, pw), *k, size), v.clone());
            }
            Val::AIdx(o) => {
                let pw = (arch.aw() / 8) as u8;
                self.add_out(self.cur_fid, (Val::Arg(*o, pw), ANY, size), v.clone());
            }
            Val::In(r, o) if arch.aligned(*r) => {
                self.add_out(self.cur_fid, (Val::In(*r, 0), *o, size), v.clone());
                let off = if *o < 0x8000 { *o } else { 0 };
                self.ramstore(Key::Fld(off, size), v);
            }
            Val::Idx(b, _) => {
                if let Some(c) = arch.ram(*b) {
                    self.ramstore(Key::RTab(c, size), v);
                } else {
                    self.record(*b, size, true, None);
                }
            }
            _ => {}
        }
    }
}

/// The lowest frame offset of a pointer into the caller's own frame that a
/// call from `ctx` gets, in a register other than the stack pointer or
/// pushed: the callee may write from there up to the entry stack.
fn escapes(ctx: &State, sp: u16) -> Option<u32> {
    let off = |v: &Val| match v {
        Val::Sp(o) => Some(*o),
        _ => None,
    };
    ctx.regs
        .iter()
        .enumerate()
        .take(15)
        .filter(|(k, _)| *k != usize::from(sp))
        .filter_map(|(_, v)| off(v))
        .chain(ctx.mem.values().filter_map(off))
        .chain(word_values(ctx).into_iter().filter_map(|v| off(&v)))
        .filter(|o| (*o as i32) < 0)
        .min_by_key(|o| *o as i32)
}

/// The aligned longs on the stack the path knows whole.
fn word_values(ctx: &State) -> Vec<Val> {
    let mut out = Vec::new();
    for (l, v) in &ctx.mem {
        if let (Loc::Sp(o), Val::Part(x, 24, 8)) = (l, v)
            && matches!(**x, Val::Sp(_))
            && ctx.mem.get(&Loc::Sp(o.wrapping_add(3))) == Some(&val::part(x, 0, 8, 32))
        {
            out.push((**x).clone());
        }
    }
    out
}

/// Drops the locals a call may have written in the caller's frame, from
/// the lowest pointer it got up to the entry stack. The bytes of return
/// addresses and of pushed code addresses stay: a callee that fills a
/// buffer does not write the linkage above it.
fn clobber(mem: &mut BTreeMap<Loc, Val>, from: Option<u32>) {
    let Some(x) = from else {
        return;
    };
    let linkage = |v: &Val| match v {
        Val::Part(w, ..) => matches!(**w, Val::Ret(_) | Val::Arg(..) | Val::K(_) | Val::In(..)),
        _ => false,
    };
    mem.retain(|l, v| match l {
        Loc::Sp(o) => !((*o as i32) >= (x as i32) && (*o as i32) < 0) || linkage(v),
        Loc::Abs(_) => true,
    });
}

fn gcd(a: u32, b: u32) -> u32 {
    if b == 0 { a } else { gcd(b, a % b) }
}

struct NoMem;

impl Mem for NoMem {
    fn load(&mut self, _addr: &Val, _size: u8) -> Val {
        Val::Top
    }

    fn store(&mut self, _addr: &Val, _size: u8, _v: &Val) {}
}

fn eval_load(arch: &dyn Arch, st: &State, a: &Val, n: u8, mem: &mut dyn Mem) -> Val {
    eval::load_at(arch, st, a, n, mem)
}

/// The name of a cell kind in the report.
pub fn key_name(k: Key) -> &'static str {
    match k {
        Key::Ram(_, 0) => "ram-record",
        Key::Ram(..) => "ram",
        Key::Fld(..) => "field",
        Key::RTab(..) => "ram-table",
        Key::Stk(..) => "stack-array",
    }
}

fn sym_name(v: &Val) -> &'static str {
    match v {
        Val::In(..) => "argument-offset",
        Val::Sp(_) => "stack",
        Val::Ret(_) | Val::Arg(..) => "return-address",
        Val::Idx(..) => "indexed",
        Val::Unk(_) | Val::RamOff(..) => "pointer",
        Val::Deref(..) => "ram-record-narrow",
        Val::Mul(_) => "scaled",
        Val::Ld(..) | Val::ALd(..) => "argument-load",
        Val::ArgOff(..) => "argument-pointer",
        Val::SpIdx(_) | Val::AIdx(_) => "stack-array",
        Val::RStr(..) => "ram-records-narrow",
        Val::Part(..) | Val::Cat(..) => "partial",
        _ => "other",
    }
}
