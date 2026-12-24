//! Recursive descent over abstract states, per frame: a function entered
//! with a context of constant argument slots. Calls resume with the
//! callee's return summaries; indirect transfers are resolved from
//! constants, ROM tables indexed by an unknown, pushed return addresses,
//! code pointers stored to RAM (flow-insensitively, replayed into every
//! site that loads the same cell) and pointers the callers pass.

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_ir::Flow;

use crate::arch::{Arch, Kind};
use crate::eval::{self, Done, Exit, Loc, Mem, State, Stop};
use crate::val::{self, Tab, Val};

/// The constant argument slots of a call context.
pub(crate) type Sig = Rc<[(u16, u32)]>;

/// A frame's index.
pub(crate) type Fid = usize;

/// A flow-insensitive memory cell.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub(crate) enum Key {
    Ram(u32, u8),
    Fld(u32, u8),
    RTab(u32, u8),
}

impl Key {
    fn of(v: &Val) -> Option<Key> {
        match v {
            Val::Ram(a, s) => Some(Key::Ram(*a, *s)),
            Val::Fld(a, s) => Some(Key::Fld(*a, *s)),
            Val::RTab(a, s) => Some(Key::RTab(*a, *s)),
            _ => None,
        }
    }

    fn size(self) -> u8 {
        match self {
            Key::Ram(_, s) | Key::Fld(_, s) | Key::RTab(_, s) => s,
        }
    }
}

/// Where a value a frame stores comes from in each caller.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub(crate) enum ArgSrc {
    /// The ROM long at a pointer slot plus an offset.
    Load(u16, u32),
    /// A slot's value.
    Reg(u16),
    /// The caller's stack at its stack pointer plus an offset.
    Stack(u32),
}

/// How an indirect transfer goes on.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) enum Via {
    Jump,
    Call(u64),
}

/// A frame: entry, context and how it was found.
pub(crate) struct Frame {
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
}

/// An indirect transfer and what resolved it.
#[derive(Clone, Debug, Default)]
pub struct Site {
    /// `jump` or `call`.
    pub kind: &'static str,
    /// How the targets were found, or why none were.
    pub how: BTreeSet<String>,
    /// The targets.
    pub targets: BTreeSet<u32>,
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
const CTX_CAP: usize = 8;
const MAX_VISITS: u16 = 12;
const ARG_DEPTH: u8 = 6;

/// A site in frame `.0` at `.1` waiting on slot `.4` of the callers of
/// another frame, `.5` levels up.
type UpWatch = (Fid, u64, State, Via, u16, u8);

/// The tunable limits of a walk.
#[derive(Clone, Copy, Debug)]
pub(crate) struct Limits {
    pub steps: u64,
}

pub(crate) struct Engine<'a> {
    pub arch: &'a dyn Arch,
    pub frames: Vec<Frame>,
    fids: HashMap<(u32, Sig), Fid>,
    pub funcs: BTreeMap<u32, String>,
    nctx: HashMap<u32, HashSet<Sig>>,
    states: HashMap<(Fid, u64), State>,
    visits: HashMap<(Fid, u64), u16>,
    wl: VecDeque<(Fid, u64)>,
    labels: HashSet<u64>,
    pub found: BTreeMap<u32, u8>,
    pub frame_of: HashMap<u32, BTreeSet<Fid>>,
    rets: HashMap<Fid, Vec<Summary>>,
    pending: HashMap<Fid, Vec<Pend>>,
    pub stores: BTreeMap<Key, BTreeSet<u32>>,
    watch: HashMap<Key, Vec<Watch>>,
    dwatch: HashMap<u32, Vec<(u32, Watch)>>,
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
    pub assumed: BTreeSet<u64>,
    pub stops: BTreeMap<u64, Stop>,
    pub invalid: BTreeMap<u64, Fid>,
    pub ram_targets: BTreeSet<(u32, &'static str)>,
    pub accesses: BTreeSet<Access>,
    pub writers: BTreeMap<u32, BTreeSet<Fid>>,
    watch_lo: u32,
    watch_hi: u32,
    last_byte: Option<(u64, u32, u32)>,
    cur_fid: Fid,
    cur_pc: u64,
    pub steps: u64,
    pub truncated: bool,
    limits: Limits,
    io_lo: u32,
}

impl<'a> Engine<'a> {
    pub(crate) fn new(arch: &'a dyn Arch, datarefs: Vec<u32>, limits: Limits) -> Engine<'a> {
        Engine {
            arch,
            frames: Vec::new(),
            fids: HashMap::new(),
            funcs: BTreeMap::new(),
            nctx: HashMap::new(),
            states: HashMap::new(),
            visits: HashMap::new(),
            wl: VecDeque::new(),
            labels: HashSet::new(),
            found: BTreeMap::new(),
            frame_of: HashMap::new(),
            rets: HashMap::new(),
            pending: HashMap::new(),
            stores: BTreeMap::new(),
            watch: HashMap::new(),
            dwatch: HashMap::new(),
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
            assumed: BTreeSet::new(),
            stops: BTreeMap::new(),
            invalid: BTreeMap::new(),
            ram_targets: BTreeSet::new(),
            accesses: BTreeSet::new(),
            writers: BTreeMap::new(),
            last_byte: None,
            watch_lo: 1,
            watch_hi: 0,
            cur_fid: 0,
            cur_pc: 0,
            steps: 0,
            truncated: false,
            limits,
            io_lo: u32::MAX,
        }
    }

    /// Records accesses at constant addresses from `lo` up, and the frames
    /// of the instructions that write `wlo..=whi`.
    pub(crate) fn watch_writes(&mut self, io_lo: u32, wlo: u32, whi: u32) {
        self.io_lo = io_lo;
        self.watch_lo = wlo;
        self.watch_hi = whi;
    }

    /// The frames that call `fid` and their call sites.
    pub(crate) fn callers_of(&self, fid: Fid) -> Vec<(Fid, u32)> {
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

    pub(crate) fn add_frame(&mut self, t: u32, kind: &str, sig: Sig) -> Fid {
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
        let ctx = self.entry_ctx(&sig);
        self.push(fid, u64::from(t), ctx);
        fid
    }

    fn push(&mut self, fid: Fid, pc: u64, ctx: State) -> bool {
        let k = (fid, pc);
        let ctx = match self.states.get(&k) {
            Some(old) => {
                let v = self.visits.entry(k).or_insert(0);
                *v += 1;
                let nc = old.meet(&ctx, *v > MAX_VISITS);
                if nc == *old {
                    return false;
                }
                nc
            }
            None => ctx,
        };
        self.states.insert(k, ctx);
        self.wl.push_back(k);
        true
    }

    pub(crate) fn run(&mut self) {
        loop {
            self.drain();
            if self.truncated || !self.assume_returns() {
                break;
            }
        }
    }

    /// Goes on after each indirect call whose targets are still unknown,
    /// as if it returned with every data and address register unknown:
    /// the site stays unresolved in the report.
    fn assume_returns(&mut self) -> bool {
        let mut any = false;
        let open = std::mem::take(&mut self.open_calls);
        for (fid, pc, ret, ctx) in &open {
            let resolved = self.indirect.get(pc).is_some_and(|s| !s.targets.is_empty());
            if resolved || !self.arch.code(*ret as u32) {
                continue;
            }
            let mut st = ctx.clone();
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
            any |= self.push(*fid, *ret, st);
        }
        self.open_calls = open;
        any
    }

    fn drain(&mut self) {
        while let Some((fid, pc)) = self.wl.pop_front() {
            let Some(ctx) = self.states.get(&(fid, pc)).cloned() else {
                continue;
            };
            self.block(fid, pc, ctx);
            self.steps += 1;
            if self.steps > self.limits.steps {
                self.truncated = true;
                break;
            }
        }
    }

    fn block(&mut self, fid: Fid, start: u64, ctx: State) {
        let mut st = ctx;
        let mut pc = start;
        let mut first = true;
        loop {
            if !first && self.states.contains_key(&(fid, pc)) {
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
            } = eval::run(arch, &ins.block, &st, self);
            st = state;
            arch.fixup(&mut st.regs);
            if let Some(s) = stop {
                self.stops.insert(pc, s);
                return;
            }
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
                    self.push(fid, n, st);
                    return;
                }
                (
                    Flow::Jump,
                    Exit::Select {
                        taken, not_taken, ..
                    },
                ) => {
                    for t in [taken, not_taken] {
                        if Some(t) == arch.halt() {
                            self.stops.insert(pc, Stop::Halted);
                            continue;
                        }
                        if self.code_target(t, "jump") {
                            self.labels.insert(t);
                            self.push(fid, t, st.clone());
                        }
                    }
                    return;
                }
                (Flow::Jump, Exit::Dyn(v)) => {
                    self.resolve(fid, pc, st, Via::Jump, &v);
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
                    self.resolve(fid, pc, st, Via::Call(ret), &v);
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
                        self.resolve(fid, pc, st, Via::Jump, &v);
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
            Val::Idx(..) | Val::Unk(_) | Val::Mul(_) | Val::Ld(..) => Val::Top,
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
        let st = State { regs, mem };
        if target == Val::Ret(0) {
            self.push(caller, retpc, st);
            return;
        }
        let t = self.subst(&target, &cctx, retpc);
        match t {
            Val::K(k) => {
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

    fn ret(&mut self, fid: Fid, st: State, target: Val) {
        let list = self.rets.entry(fid).or_default();
        let idx = match list.iter().position(|s| s.target == target) {
            Some(i) => {
                let nc = list[i].state.meet(&st, false);
                if nc == list[i].state {
                    return;
                }
                list[i].state = nc;
                i
            }
            None => {
                list.push(Summary { target, state: st });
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

    fn resolve(&mut self, fid: Fid, pc: u64, ctx: State, via: Via, tv: &Val) {
        if let Via::Call(ret) = via {
            self.open_calls.push((fid, pc, ret, ctx.clone()));
        }
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        match tv {
            Val::K(t) => self.take_target(fid, pc, &ctx, via, *t, None),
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
                self.watch_deref(fid, pc, &ctx, via, *c, *o);
                self.watch_key(fid, pc, &ctx, via, Key::Fld(*o, *n), "");
            }
            Val::In(r, 0) => {
                self.site(pc, kind, "argument");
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
                self.watch_deref(fid, pc, ctx, via, *c, *o);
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

    fn watch_deref(&mut self, fid: Fid, pc: u64, ctx: &State, via: Via, cell: u32, off: u32) {
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        self.site(pc, kind, "ram-record");
        let w = Watch {
            fid,
            pc,
            ctx: ctx.clone(),
            via,
        };
        let list = self.dwatch.entry(cell).or_default();
        if list
            .iter()
            .any(|(o, x)| *o == off && x.fid == fid && x.pc == pc && x.ctx == w.ctx)
        {
            return;
        }
        list.push((off, w));
        let key = Key::Ram(cell, (self.arch.aw() / 8) as u8);
        for v in self.stores.get(&key).cloned().unwrap_or_default() {
            if let Some(t) = self.deref(v, off)
                && self.is_code_ptr(t)
            {
                self.take_target(fid, pc, ctx, via, t, Some(Key::Ram(cell, 0)));
            }
        }
    }

    fn watch_key(&mut self, fid: Fid, pc: u64, ctx: &State, via: Via, key: Key, pre: &str) {
        let kind = match via {
            Via::Jump => "jump",
            Via::Call(_) => "call",
        };
        self.site(pc, kind, &format!("{pre}{}", key_name(key)));
        let w = Watch {
            fid,
            pc,
            ctx: ctx.clone(),
            via,
        };
        let list = self.watch.entry(key).or_default();
        if list
            .iter()
            .any(|x| x.fid == fid && x.pc == pc && x.ctx == w.ctx)
        {
            return;
        }
        list.push(w);
        for v in self.stores.get(&key).cloned().unwrap_or_default() {
            if self.is_code_ptr(v) || self.arch.ram(v).is_some() {
                self.take_target(fid, pc, ctx, via, v & self.mask(), Some(key));
            }
        }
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
                if self.is_code_ptr(x) || self.arch.ram(x).is_some() {
                    for w in self.watch.get(&key).cloned().unwrap_or_default() {
                        self.take_target(w.fid, w.pc, &w.ctx, w.via, x & self.mask(), Some(key));
                    }
                }
                if let Key::Ram(c, n) = key
                    && u32::from(n) * 8 == aw
                {
                    for (o, w) in self.dwatch.get(&c).cloned().unwrap_or_default() {
                        if let Some(t) = self.deref(x, o)
                            && self.is_code_ptr(t)
                        {
                            self.take_target(w.fid, w.pc, &w.ctx, w.via, t, Some(Key::Ram(c, 0)));
                        }
                    }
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

    pub(crate) fn is_code_ptr(&self, v: u32) -> bool {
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
        for _ in 0..512 {
            if p >= lim {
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
        let key = (1u8, base, size, stride);
        if let Some(x) = self.tables.get(&key) {
            return x.clone();
        }
        self.tab_bases.insert(base);
        let mut out = Vec::new();
        if u32::from(size) * 8 == self.arch.aw() {
            for k in 0..256u32 {
                let p = base.wrapping_add(k.wrapping_mul(stride));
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
        let key = (2u8, base, 0, 0);
        if let Some(x) = self.tables.get(&key) {
            return x.clone();
        }
        let mut out = Vec::new();
        if let Some(i0) = self.arch.lift(u64::from(base)) {
            let stride = u32::from(i0.len);
            let want_branch = matches!(i0.kind, Kind::Bra | Kind::Jmp);
            let mut p = base;
            for _ in 0..512 {
                let Some(i) = self.arch.lift(u64::from(p)) else {
                    break;
                };
                if u32::from(i.len) != stride {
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
                p += stride;
            }
        }
        let out: Rc<[u32]> = Rc::from(out);
        self.tables.insert(key, out.clone());
        out
    }

    /// Adds the roots: `(address, kind)`.
    pub(crate) fn root(&mut self, t: u32, kind: &str) {
        if self.is_code_ptr(t) || (self.arch.low() == 0 && self.arch.lift(u64::from(t)).is_some()) {
            self.add_frame(t, kind, Rc::from(Vec::new()));
        }
    }

    /// The ROM addresses this walk read as data, for the next round.
    pub(crate) fn datarefs(&self) -> Vec<u32> {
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
                    Val::RTab(c, size)
                } else {
                    self.record(b, size, false, None);
                    Val::Top
                }
            }
            Val::Unk(o) => Val::Fld(*o, size),
            Val::RamOff(c, o) => Val::Deref(*c, *o, size),
            Val::In(r, o) if arch.aligned(*r) => Val::Ld(*r, *o, size),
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
            Val::In(r, o) if arch.aligned(*r) => {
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
pub(crate) fn key_name(k: Key) -> &'static str {
    match k {
        Key::Ram(_, 0) => "ram-record",
        Key::Ram(..) => "ram",
        Key::Fld(..) => "field",
        Key::RTab(..) => "ram-table",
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
        Val::Ld(..) => "argument-load",
        Val::Part(..) | Val::Cat(..) => "partial",
        _ => "other",
    }
}
