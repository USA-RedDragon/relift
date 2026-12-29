use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_cpu_z80::{
    DecodeError, Entry, Group, HALF, LiftError, Options, SyncPolicy, Variant, decode, lift_bytes,
    regs,
};
use relift_ir::{Block, Flow, IoMap, dce, simplify};

use crate::eval::{self, Done, Exit, Facts, Need, Src, force, read_cell};
use crate::image::{Byte, Machine};
use crate::report::{CodeSrc, Loc, Report, UnresolvedKind};
use crate::state::{Effects, Frame, Key, MemKind, State, TAG_LIFE};

use crate::val::Abs;

const KEY_STATES: usize = 24;

const RUN_STEPS: u32 = 1 << 16;

const TRAIL_MAX: usize = 8;

const REPLAY_SET_MAX: usize = 64;

const SHADOW_MAX: usize = 16;
const IM2_MAX: usize = 4;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Config {
    pub nmi: bool,
    pub irq: bool,
    pub budget: Option<u64>,
    pub join_reset: bool,
}

/// Discover reachable code with the caller's mapping and interrupt policy.
#[must_use]
pub fn analyze_machine<'a>(machine: Box<dyn Machine + 'a>, config: Config) -> Report {
    let mut d = Driver::with_image(machine, config);
    if config.join_reset {
        d.insert(d.reset());
    } else {
        d.reset_key = Some(d.reset().key());
        d.queue_reset();
    }
    d.run();
    if !d.report.stats.truncated {
        for (loc, cell) in std::mem::take(&mut d.deferred_fetches) {
            if !d.facts.cells.contains_key(&cell) {
                d.unresolved(loc, UnresolvedKind::RamUnknown);
            }
        }
    }
    d.report.stats.keys = d.keys.len();
    d.report
}

type Mapping = ([u32; 4], u32, u16);

const ENTRY_SPS: usize = 16;
const IRQ_WORD_TAG: u32 = 1 << 31;
#[derive(Clone, Copy)]
struct DirectTransfer {
    operands_at: u8,
    len: u8,
    conditional: bool,
    call: bool,
}

impl DirectTransfer {
    fn decode(bytes: &[u8]) -> Option<Self> {
        let (group, op) = decode(bytes).ok()?;
        let operands_at = match group {
            Group::Base => 1,
            Group::Dd | Group::Fd => 2,
            _ => return None,
        };
        let (operand_count, conditional, call) = match op {
            0x10 | 0x20 | 0x28 | 0x30 | 0x38 => (1, true, false),
            0x18 => (1, false, false),
            0xC3 => (2, false, false),
            0xCD => (2, false, true),
            _ if op & 0xC7 == 0xC2 => (2, true, false),
            _ if op & 0xC7 == 0xC4 => (2, true, true),
            _ => return None,
        };
        Some(Self {
            operands_at,
            len: operands_at + operand_count,
            conditional,
            call,
        })
    }

    fn probe_bytes(self, prefix: &[u8], after: u16) -> [u8; 4] {
        let start = usize::from(self.operands_at);
        let end = usize::from(self.len);
        let mut bytes = [0; 4];
        bytes[..start].copy_from_slice(&prefix[..start]);
        if end - start == 1 {
            bytes[start] = 1;
        } else {
            bytes[start..end].copy_from_slice(&after.wrapping_add(1).to_le_bytes());
        }
        bytes
    }
}

type LiftedInsn = Result<(Rc<Block>, u8), LiftError>;

struct FetchBytes {
    first: Byte,
    bytes: Vec<u8>,
    pending: Option<u16>,
    opaque_transfer: Option<DirectTransfer>,
}

/// The most values of a code byte in RAM a path forks over.
const FETCH_FORKS: usize = 4;

/// Why an instruction's bytes could not be read.
enum Fetch {
    Deferred(u16),
    Unreachable,
    /// Nothing known: an open transfer of this kind.
    Open(UnresolvedKind),
    /// The RAM cell holds one of these few values: go on with each.
    Fork(u16, Vec<u32>),
}

enum Work {
    Reset,
    Path(Box<State>),
    Root(Mapping, Entry),
    FiniteIm2(Mapping),
}

#[derive(Default)]
struct Slot {
    states: Vec<State>,
    widened: Option<State>,
}

/// A function analysed once per entry state for all its callers.
struct Sum {
    entry: u16,
    callers: Vec<State>,
    returns: Vec<State>,
    inline: bool,
}

/// The context of an interrupt handler's path: its stack is keyed from the
/// handler's entry.
const IRQ_CTX: u32 = u32::MAX - 1;

/// The context of a top-level path after an `ld sp,nn`: its stack is keyed
/// from that load, as a callee's is from its entry.
const TOP_CTX: u32 = u32::MAX - 2;

struct Trail {
    pre: State,
    leaf: Src,
    blocks: Vec<Rc<Block>>,
}

struct Driver<'a> {
    img: Box<dyn Machine + 'a>,
    config: Config,
    opts: Options,
    lifted: HashMap<(u64, [u8; 4]), LiftedInsn>,
    reset_key: Option<Key>,
    reset_pending: bool,
    keys: HashMap<Key, Slot>,
    work: VecDeque<Work>,
    facts: Facts,
    readers: HashMap<u16, HashSet<Key>>,
    finite_jump_readers: HashSet<Key>,
    deferred_fetches: HashSet<(Loc, u16)>,
    growth: HashMap<u16, u16>,
    irq_word_growth: HashMap<u16, u16>,
    irq_in: HashMap<Mapping, State>,
    im2_in: HashMap<Mapping, State>,
    nmi_in: HashMap<Mapping, State>,
    code_forks: HashSet<(u16, u32)>,
    sums: Vec<Sum>,
    sum_of: HashMap<Key, u32>,
    report: Report,
}

impl<'a> Driver<'a> {
    fn reset(&self) -> State {
        State::reset_in(self.img.power_on(), self.img.power_ctl(), self.img.mem())
    }

    fn with_image(img: Box<dyn Machine + 'a>, config: Config) -> Driver<'a> {
        Driver {
            img,
            config,
            opts: Options {
                map: IoMap::memory(),
                sync: SyncPolicy::Blocks,
                live_operands: false,
                m1_extra: 0,
                variant: Variant::Z80,
            },
            lifted: HashMap::new(),
            reset_key: None,
            reset_pending: false,
            keys: HashMap::new(),
            work: VecDeque::new(),
            facts: Facts::default(),
            readers: HashMap::new(),
            finite_jump_readers: HashSet::new(),
            deferred_fetches: HashSet::new(),
            growth: HashMap::new(),
            irq_word_growth: HashMap::new(),
            irq_in: HashMap::new(),
            im2_in: HashMap::new(),
            nmi_in: HashMap::new(),
            code_forks: HashSet::new(),
            sums: Vec::new(),
            sum_of: HashMap::new(),
            report: Report::default(),
        }
    }

    fn run(&mut self) {
        if let Some(l) = self.loc_at(&self.reset(), 0) {
            self.report.entries.insert(l);
        }
        loop {
            self.drain();
            if self.report.stats.truncated {
                return;
            }
            let cold: Vec<u16> = self
                .readers
                .keys()
                .copied()
                .filter(|c| !self.facts.cells.contains_key(c) && !self.facts.cold.contains(c))
                .collect();
            if cold.is_empty() {
                return;
            }
            for c in cold {
                self.facts.cold.insert(c);
                let keys: Vec<Key> = self.readers[&c].iter().cloned().collect();
                for k in keys {
                    self.requeue(&k);
                }
            }
        }
    }

    fn drain(&mut self) {
        while let Some(w) = self.work.pop_front() {
            if self
                .config
                .budget
                .is_some_and(|budget| self.report.stats.steps >= budget)
            {
                self.report.stats.truncated = true;
                return;
            }
            self.report.stats.runs += 1;
            match w {
                Work::Reset => {
                    self.reset_pending = false;
                    self.path(self.reset());
                }
                Work::Path(s) => self.path(*s),
                Work::Root(m, e) => self.root(m, e),
                Work::FiniteIm2(m) => self.finite_im2(m),
            }
        }
    }

    fn loc_at(&self, st: &State, pc: u16) -> Option<Loc> {
        match self.img.locate(st, pc) {
            Byte::Bios(_) => Some(Loc {
                addr: pc,
                src: CodeSrc::Bios,
            }),
            Byte::Rom(off) => Some(Loc {
                addr: pc,
                src: CodeSrc::Rom { bank: off / 0x4000 },
            }),
            Byte::Cart(off) => Some(Loc {
                addr: pc,
                src: CodeSrc::Cart { unit: off / 0x2000 },
            }),
            _ => None,
        }
    }

    fn fetch(&self, st: &State) -> Result<FetchBytes, Fetch> {
        let first = self.img.locate(st, st.pc);
        let mut bytes = Vec::with_capacity(4);
        let mut pending = None;
        let mut opaque_transfer: Option<DirectTransfer> = None;
        for i in 0..4u16 {
            if opaque_transfer.is_some_and(|t| i == u16::from(t.len)) {
                break;
            }
            let at = st.pc.wrapping_add(i);
            let b = match self.img.locate(st, at) {
                Byte::Rom(off) => Some(self.img.rom_byte(off)),
                Byte::Cart(off) => Some(self.img.cart_byte(off)),
                Byte::Bios(off) => Some(self.img.bios_byte(off)),
                Byte::Value(v) => Some(v),
                Byte::Ram(c) => {
                    if self.img.static_copies() && !st.code_cells.contains(&c) {
                        if i == 0 {
                            return Err(Fetch::Open(UnresolvedKind::RamUnwritten));
                        }
                        break;
                    }
                    let mut scratch = Vec::new();
                    let v = if self.img.static_copies() {
                        st.ram.get(c).cloned().unwrap_or(Abs::T)
                    } else {
                        read_cell(st, &self.facts, c, &mut scratch)
                    };
                    if !self.img.static_copies()
                        && !st.ram.contains_key(c)
                        && !self.facts.cells.contains_key(&c)
                    {
                        if i == 0 {
                            return Err(Fetch::Deferred(c));
                        }
                        pending = Some(c);
                        break;
                    }
                    if i == 0 && v == Abs::B {
                        return Err(Fetch::Unreachable);
                    }
                    if self.img.fork_ram_bytes()
                        && i == 0
                        && v.k().is_none()
                        && let Some(e) = v.elems().filter(|e| e.len() <= FETCH_FORKS)
                    {
                        return Err(Fetch::Fork(c, e));
                    }
                    if v != Abs::B
                        && v.k().is_none()
                        && matches!(first, Byte::Ram(_))
                        && !self.img.static_copies()
                        && let Some(t) = DirectTransfer::decode(&bytes)
                        && i < u16::from(t.len)
                    {
                        opaque_transfer = Some(t);
                        continue;
                    }
                    v.k().map(|v| v as u8)
                }
                Byte::Unknown => None,
            };
            match b {
                Some(b) if opaque_transfer.is_none() => bytes.push(b),
                Some(_) => {}
                None if opaque_transfer.is_some() => {
                    return Err(Fetch::Open(UnresolvedKind::RamUnknown));
                }
                None => break,
            }
        }
        if bytes.is_empty() {
            return Err(Fetch::Open(match first {
                Byte::Ram(_) => UnresolvedKind::RamUnknown,
                Byte::Unknown
                    if !self.img.static_copies()
                        && st.pc >= 0x8000
                        && st.banks[2].k().is_some() =>
                {
                    UnresolvedKind::CartRam
                }
                _ => UnresolvedKind::BankUnknown,
            }));
        }
        Ok(FetchBytes {
            first,
            bytes,
            pending,
            opaque_transfer,
        })
    }

    fn lift(&mut self, bytes: &[u8], pc: u64) -> LiftedInsn {
        let mut w = [0u8; 4];
        w[..bytes.len()].copy_from_slice(bytes);
        let key = (pc | (bytes.len() as u64) << 40, w);
        if let Some(l) = self.lifted.get(&key) {
            return l.clone();
        }
        let l = lift_bytes(bytes, pc, &self.opts)
            .map(|l| (Rc::new(dce(&simplify(&l.block))), l.len as u8));
        self.lifted.insert(key, l.clone());
        l
    }

    fn defer_fetch(&mut self, pc: u16, bytes: Vec<u8>, cell: u16, start: Key) {
        self.readers.entry(cell).or_default().insert(start);
        self.deferred_fetches.insert((
            Loc {
                addr: pc,
                src: CodeSrc::Ram { bytes },
            },
            cell,
        ));
    }

    fn unresolved(&mut self, loc: Loc, kind: UnresolvedKind) {
        self.report.unresolved.entry(loc).or_default().insert(kind);
    }

    fn assume_return(&mut self, st: &State) {
        let Some(f) = st.calls.last().copied() else {
            if st.ctx != 0 {
                let mut r = st.clone();
                for (i, v) in r.regs.iter_mut().enumerate() {
                    let keep = [regs::IX, regs::IY, regs::IFF1, regs::IFF2, regs::IM]
                        .iter()
                        .any(|k| k.index() == i);
                    if !keep {
                        *v = Abs::T;
                    }
                }
                let all: Vec<usize> = (0..r.regs.len()).collect();
                r.note(&all, &[], false);
                r.regs[regs::SP.index()] = Abs::K(u32::from(st.base.wrapping_add(2)));
                self.return_to_callers(r);
            }
            return;
        };
        let mut s = st.clone();
        for (i, r) in s.regs.iter_mut().enumerate() {
            let keep = [regs::IX, regs::IY, regs::IFF1, regs::IFF2, regs::IM]
                .iter()
                .any(|k| k.index() == i);
            if !keep {
                *r = Abs::T;
            }
        }
        s.regs[regs::SP.index()] = Abs::K(u32::from(f.sp.wrapping_add(2)));
        s.regs[regs::EIDELAY.index()] = Abs::K(0);
        s.pc = f.ret;
        s.calls.pop();
        s.tag = None;
        if let Some(l) = self.loc_at(&s, f.ret) {
            self.report.assumed_returns.insert(l);
        }
        self.insert(s);
    }

    fn enter(&mut self, caller: &State, t: u16, f: Frame) -> Option<State> {
        let mut e = caller.clone();
        e.pc = t;
        e.calls.clear();
        e.base = f.sp;
        e.ctx = u32::MAX;
        e.irq_sp = None;
        let stack = [e.ram_cell(f.sp), e.ram_cell(f.sp.wrapping_add(1))];
        e.guard = Some(stack);
        for c in stack {
            e.ram.insert(c, Abs::T);
            Rc::make_mut(&mut e.code_cells).remove(&c);
        }
        e.eff = Some(Rc::new(Effects::default()));
        let n = self.sums.len() as u32 + 1;
        let id = *self.sum_of.entry(e.key()).or_insert(n);
        if id == n {
            self.sums.push(Sum {
                entry: t,
                callers: Vec::new(),
                returns: Vec::new(),
                inline: false,
            });
        }
        let sum = &mut self.sums[id as usize - 1];
        if sum.inline {
            return None;
        }
        let mut c = caller.clone();
        c.pc = f.ret;
        if !sum.callers.contains(&c) {
            sum.callers.push(c.clone());
            let rets = sum.returns.clone();
            for r in rets {
                let s = Self::resume(&c, &r);
                self.insert(s);
            }
        }
        e.ctx = id;
        Some(e)
    }

    fn paged_seed(&mut self, s: &State, bytes: &[u8]) {
        let Some(p) = self.img.paged_call(s, s.pc, bytes) else {
            return;
        };
        let mut e = self.reset();
        e.banks = s.banks.clone();
        e.banks[p.slot] = Abs::K(p.bank);
        e.ctl = s.ctl.clone();
        e.regs.fill(Abs::T);
        e.pc = p.target;
        if let Some(l) = self.loc_at(&e, e.pc) {
            self.report.entries.insert(l);
        }
        self.insert(e);
    }

    /// The caller `c` (at its return address, SP below the return
    /// address) after its callee returned in state `r`.
    fn resume(c: &State, r: &State) -> State {
        let mut s = c.clone();
        let eff = r.eff.clone().unwrap_or_default();
        let mut set = Vec::new();
        for i in 0..s.regs.len() {
            if eff.regs & (1 << i) != 0 && i != regs::SP.index() && i != regs::PC.index() {
                s.regs[i] = r.regs[i].clone();
                set.push(i);
            }
        }
        if let Some(sp) = c.sp() {
            s.regs[regs::SP.index()] = Abs::K(u32::from(sp.wrapping_add(2)));
            let cs = s.ram_cell(sp);
            let mut cells = Vec::new();
            for &cell in &eff.cells {
                if cell == cs || cell == s.ram_cell(sp.wrapping_add(1)) {
                    continue;
                }
                s.ram
                    .insert(cell, r.ram.get(cell).cloned().unwrap_or(Abs::T));
                if r.code_cells.contains(&cell) {
                    Rc::make_mut(&mut s.code_cells).insert(cell);
                } else if s.code_cells.contains(&cell) {
                    Rc::make_mut(&mut s.code_cells).remove(&cell);
                }
                cells.push(cell);
            }
            s.note(&set, &cells, eff.wild);
        }
        for i in 0..4 {
            if eff.banks & (1 << i) != 0 {
                s.banks[i] = r.banks[i].clone();
                s.note_bank(i);
            }
        }
        if eff.banks & (1 << 4) != 0 {
            s.ctl = r.ctl.clone();
            s.note_bank(4);
        }
        s
    }

    /// A return of the function analysed for all callers that `r` runs
    /// in: every caller goes on after it.
    fn return_to_callers(&mut self, r: State) {
        let Some(sum) = self.sums.get_mut((r.ctx as usize).wrapping_sub(1)) else {
            return;
        };
        if sum.inline {
            return;
        }
        if sum.returns.contains(&r) {
            return;
        }
        sum.returns.push(r.clone());
        let callers = sum.callers.clone();
        for c in callers {
            let s = Self::resume(&c, &r);
            if let Some(l) = self.loc_at(&s, s.pc) {
                self.report.assumed_returns.remove(&l);
            }
            self.insert(s);
        }
    }

    /// Runs the function of `ctx` inline in each caller from now on: it
    /// touched its return address or left its frame.
    fn unsummarize(&mut self, ctx: u32) {
        let Some(sum) = self.sums.get_mut((ctx as usize).wrapping_sub(1)) else {
            return;
        };
        if sum.inline {
            return;
        }
        sum.inline = true;
        let t = sum.entry;
        let callers = std::mem::take(&mut sum.callers);
        for mut s in callers {
            let sp = s.sp();
            let ret = s.pc;
            s.pc = t;
            s.track_calls(sp.map(|sp| Frame { ret, sp }));
            self.insert(s);
        }
    }

    fn escapes(s: &State, d: &Done) -> bool {
        if s.ctx == 0 || s.ctx == IRQ_CTX || s.ctx == TOP_CTX {
            return false;
        }
        d.touch
            || d.lost_store
            || (d.flow != Flow::Return
                && match d.state.sp() {
                    None => true,
                    Some(sp) => {
                        let r = sp.wrapping_sub(s.base);
                        r != 0 && r < 0x8000
                    }
                })
    }

    fn insert(&mut self, mut s: State) {
        if self.img.summaries() {
            s.tag = None;
            s.tag_age = 0;
        }
        let key = s.key();
        let slot = self.keys.entry(key).or_default();
        if let Some(w) = &slot.widened {
            let n = w.widen(&s);
            if &n != w {
                slot.widened = Some(n.clone());
                self.work.push_back(Work::Path(Box::new(n)));
            }
            return;
        }
        if slot.states.contains(&s) {
            return;
        }
        if slot.states.len() < KEY_STATES {
            slot.states.push(s.clone());
            self.work.push_back(Work::Path(Box::new(s)));
            return;
        }
        let w = slot.states.iter().fold(s, |acc, x| acc.widen(x));
        slot.states.clear();
        slot.widened = Some(w.clone());
        self.work.push_back(Work::Path(Box::new(w)));
    }

    fn queue_reset(&mut self) {
        if !self.reset_pending {
            self.reset_pending = true;
            self.work.push_back(Work::Reset);
        }
    }

    fn requeue(&mut self, key: &Key) {
        if self.reset_key.as_ref() == Some(key) {
            self.queue_reset();
        }
        if let Some(slot) = self.keys.get(key) {
            for s in slot.states.iter().chain(&slot.widened) {
                self.work.push_back(Work::Path(Box::new(s.clone())));
            }
        }
    }

    fn record(&mut self, d: &Done, irq: bool, start: &Key) {
        let mut dirty = Vec::new();
        if d.lost_store && !self.facts.word_wild {
            self.facts.word_wild = true;
            dirty.extend(self.facts.irq_cells.keys().copied());
            for key in std::mem::take(&mut self.finite_jump_readers) {
                self.requeue(&key);
            }
        }
        for (c, v, half) in &d.stores {
            let mut maps: Vec<&mut HashMap<u16, Abs>> = vec![&mut self.facts.cells];
            if irq {
                maps.push(&mut self.facts.irq_cells);
            }
            if !half {
                maps.push(&mut self.facts.bytes);
            }
            for m in &mut maps {
                if grow(m, &mut self.growth, *c, v) {
                    dirty.push(*c);
                }
            }
        }
        for (c, v) in &d.words {
            let global = grow(&mut self.facts.words, &mut self.growth, *c, v);
            let interrupt =
                irq && grow(&mut self.facts.irq_words, &mut self.irq_word_growth, *c, v);
            if global || interrupt {
                dirty.push(*c);
                dirty.push(c.wrapping_add(1));
            }
        }
        for c in &d.reads {
            self.readers.entry(*c).or_default().insert(start.clone());
        }
        dirty.sort_unstable();
        dirty.dedup();
        for c in dirty {
            let keys: Vec<Key> = self
                .readers
                .get(&c)
                .map(|k| k.iter().cloned().collect())
                .unwrap_or_default();
            for k in keys {
                self.requeue(&k);
            }
        }
    }

    fn mapping(st: &State) -> Option<Mapping> {
        Some((
            [
                st.banks[0].k()?,
                st.banks[1].k()?,
                st.banks[2].k()?,
                st.banks[3].k()?,
            ],
            st.ctl.k()?,
            st.sp()?,
        ))
    }

    fn contribute(&mut self, st: &State) {
        if st.irq {
            return;
        }
        let Some(m) = Self::mapping(st) else {
            return;
        };
        if st.interruptible() && self.config.irq {
            let ims: Vec<Entry> = match st.reg(regs::IM).elems() {
                Some(e) => e
                    .into_iter()
                    .filter_map(|i| Entry::maskable(i as u8))
                    .collect(),
                None => vec![Entry::Im0, Entry::Im1, Entry::Im2],
            };
            let im2 = ims.contains(&Entry::Im2);
            if Self::merge_in(&mut self.irq_in, m, st, false) {
                for e in ims {
                    self.work.push_back(Work::Root(m, e));
                }
            }
            if im2
                && Self::merge_in(&mut self.im2_in, m, st, true)
                && self.im2_in[&m].reg(regs::I).is_set()
            {
                self.work.push_back(Work::FiniteIm2(m));
            }
        }
        if self.config.nmi && Self::merge_in(&mut self.nmi_in, m, st, false) {
            self.work.push_back(Work::Root(m, Entry::Nmi));
        }
    }

    fn merge_in(map: &mut HashMap<Mapping, State>, m: Mapping, st: &State, im2: bool) -> bool {
        let shadow = [regs::AF_, regs::BC_, regs::DE_, regs::HL_, regs::IM];
        let cap = |i| {
            if im2 && i == regs::I.index() {
                Some(IM2_MAX)
            } else if shadow.iter().any(|s| s.index() == i) {
                Some(SHADOW_MAX)
            } else {
                None
            }
        };
        let n = match map.get(&m) {
            None if map.keys().filter(|k| k.0 == m.0 && k.1 == m.1).count() >= ENTRY_SPS => {
                return false;
            }
            None => {
                let mut r = st.clone();
                r.ram = st.ram.empty_like();
                r.calls.clear();
                r.ctx = 0;
                r.eff = None;
                r.guard = None;
                r.base = 0;
                r.tag = None;
                r.tag_age = 0;
                r.irq = true;
                r.pc = 0;
                if im2 && matches!(r.reg(regs::I), Abs::S(e) if e.len() > IM2_MAX) {
                    r.regs[regs::I.index()] = Abs::T;
                }
                r
            }
            Some(o) => {
                let same = o.regs.iter().zip(&st.regs).enumerate().all(|(i, (a, b))| {
                    if cap(i).is_some() {
                        a == b
                            || matches!(a, Abs::T)
                            || a.elems()
                                .zip(b.elems())
                                .is_some_and(|(x, y)| y.iter().all(|v| x.contains(v)))
                    } else {
                        a == b || matches!(a, Abs::T)
                    }
                });
                if same {
                    return false;
                }
                let mut r = o.clone();
                for (i, v) in r.regs.iter_mut().enumerate() {
                    *v = if let Some(limit) = cap(i) {
                        let j = o.regs[i].join(&st.regs[i]);
                        match &j {
                            Abs::S(e) if e.len() > limit => Abs::T,
                            _ => j,
                        }
                    } else {
                        o.regs[i].widen(&st.regs[i])
                    };
                }
                if &r == o {
                    return false;
                }
                r
            }
        };
        map.insert(m, n);
        true
    }

    fn root(&mut self, m: Mapping, e: Entry) {
        let src = match e {
            Entry::Nmi => &self.nmi_in,
            _ => &self.irq_in,
        };
        let Some(mut st) = src.get(&m).cloned() else {
            return;
        };
        st.regs[regs::PC.index()] = Abs::T;
        let Ok((block, _)) = self.lift(&[], e.addr()) else {
            return;
        };
        let start = st.key();
        match eval::run(&*self.img, &self.facts, &block, &st) {
            Ok(d) => {
                self.record(&d, true, &start);
                if let Exit::To(t) = d.exit {
                    self.enter_root(d.state, t);
                }
            }
            Err(need) => {
                for s in Self::forks(&st, need) {
                    let mut s = s;
                    s.irq = true;
                    if let Ok(d) = eval::run(&*self.img, &self.facts, &block, &s)
                        && let Exit::To(t) = d.exit
                    {
                        let mut n = d.state;
                        n.pc = t as u16;
                        self.insert(n);
                    }
                }
            }
        }
    }

    fn finite_im2(&mut self, m: Mapping) {
        let Some(mut st) = self.im2_in.get(&m).cloned() else {
            return;
        };
        let Abs::S(values) = st.reg(regs::I).clone() else {
            return;
        };
        st.regs[regs::PC.index()] = Abs::T;
        let Ok((block, _)) = self.lift(&[], Entry::Im2.addr()) else {
            return;
        };
        let facts = Facts::default();
        for &i in values.iter() {
            st.regs[regs::I.index()] = Abs::K(i);
            if let Ok(d) = eval::run(&*self.img, &facts, &block, &st)
                && !d.dead
                && d.reads.is_empty()
                && let Exit::To(target) = d.exit
            {
                self.record(&d, true, &st.key());
                self.enter_root(d.state, target);
            }
        }
    }

    fn enter_root(&mut self, mut st: State, target: u64) {
        st.pc = target as u16;
        st.calls.clear();
        st.irq_sp = st.sp();
        if self.img.summaries()
            && let Some(sp) = st.sp()
        {
            st.base = sp;
            st.ctx = IRQ_CTX;
        }
        if let Some(loc) = self.loc_at(&st, st.pc) {
            self.report.entries.insert(loc);
        }
        self.insert(st);
    }

    fn forks(st: &State, need: Need) -> Vec<State> {
        let mut out = Vec::new();
        match need {
            Need::Fork(src, elems) => {
                for v in elems {
                    let mut s = st.clone();
                    force(&mut s, src, Abs::K(v));
                    s.tag = Some((st.pc, v));
                    s.tag_age = 0;
                    out.push(s);
                }
            }
            Need::Split(..) => {}
            Need::Word([lo, hi], ws) => {
                for w in ws {
                    let mut s = st.clone();
                    s.ram.insert(lo, Abs::K(w & 0xFF));
                    s.ram.insert(hi, Abs::K(w >> 8));
                    s.tag = Some((st.pc, w));
                    s.tag_age = 0;
                    out.push(s);
                }
            }
        }
        out
    }

    fn path(&mut self, start: State) {
        let start_key = start.key();
        let mut s = start;
        let mut trail: Option<Trail> = None;
        let mut visits: HashMap<u16, u16> = HashMap::new();
        let mut n = 0u32;
        loop {
            self.report.stats.steps += 1;
            n += 1;
            let pc = s.pc;
            let FetchBytes {
                first: byte,
                bytes,
                pending,
                opaque_transfer,
            } = match self.fetch(&s) {
                Ok(x) => x,
                Err(Fetch::Deferred(cell)) => {
                    self.defer_fetch(pc, Vec::new(), cell, start_key);
                    return;
                }
                Err(Fetch::Unreachable) => return,
                Err(Fetch::Fork(c, elems)) => {
                    for v in elems {
                        if self.code_forks.insert((pc, v)) {
                            let mut f = s.clone();
                            f.ram.insert(c, Abs::K(v));
                            f.tag = None;
                            self.insert(f);
                        }
                    }
                    return;
                }
                Err(Fetch::Open(kind)) => {
                    let loc = Loc {
                        addr: pc,
                        src: CodeSrc::Ram { bytes: Vec::new() },
                    };
                    self.unresolved(loc, kind);
                    self.assume_return(&s);
                    return;
                }
            };
            if let Some(transfer) = opaque_transfer {
                if let Some(cell) = pending {
                    self.defer_fetch(pc, bytes, cell, start_key);
                    return;
                }
                let loc = Loc {
                    addr: pc,
                    src: CodeSrc::Ram { bytes },
                };
                self.report.instructions.insert(loc.clone(), transfer.len);
                if let Some(m) = Self::mapping(&s) {
                    self.report.mappings.insert([m.0[0], m.0[1], m.0[2]]);
                }
                self.contribute(&s);
                if self.follow_finite_ram_jump(&loc, &s, &start_key) {
                    return;
                }
                self.follow_opaque_transfer(&loc, transfer, s, &start_key);
                return;
            }
            let lifted = self.lift(&bytes, u64::from(pc)).and_then(|(block, len)| {
                if matches!(byte, Byte::Ram(_))
                    && pending.is_some()
                    && usize::from(len) > bytes.len()
                {
                    Err(LiftError::Decode(DecodeError::Short))
                } else {
                    Ok((block, len))
                }
            });
            let (block, len) = match lifted {
                Ok(lifted) => lifted,
                Err(err) => {
                    if matches!(byte, Byte::Ram(_))
                        && matches!(err, LiftError::Decode(_))
                        && let Some(cell) = pending
                    {
                        self.defer_fetch(pc, bytes, cell, start_key);
                        return;
                    }
                    let kind = match byte {
                        Byte::Ram(_) => UnresolvedKind::RamUnknown,
                        _ => UnresolvedKind::BankUnknown,
                    };
                    let loc = Loc {
                        addr: pc,
                        src: CodeSrc::Ram { bytes },
                    };
                    self.unresolved(loc, kind);
                    self.assume_return(&s);
                    return;
                }
            };
            let loc = match byte {
                Byte::Rom(off) => Loc {
                    addr: pc,
                    src: CodeSrc::Rom { bank: off / 0x4000 },
                },
                Byte::Bios(_) => Loc {
                    addr: pc,
                    src: CodeSrc::Bios,
                },
                Byte::Cart(off) => Loc {
                    addr: pc,
                    src: CodeSrc::Cart { unit: off / 0x2000 },
                },
                Byte::Value(0xFF) => Loc {
                    addr: pc,
                    src: CodeSrc::Open,
                },
                Byte::Value(_) => {
                    let loc = Loc {
                        addr: pc,
                        src: CodeSrc::Ram { bytes },
                    };
                    self.unresolved(loc, UnresolvedKind::BankUnknown);
                    return;
                }
                _ => Loc {
                    addr: pc,
                    src: CodeSrc::Ram {
                        bytes: bytes[..usize::from(len).min(bytes.len())].to_vec(),
                    },
                },
            };
            if !self.img.instruction_fits(byte, pc, len) {
                self.unresolved(loc, UnresolvedKind::BankUnknown);
                return;
            }
            self.report.instructions.insert(loc.clone(), len);
            if self.img.static_copies() {
                self.report
                    .encodings
                    .entry(loc.clone())
                    .or_default()
                    .insert(bytes[..usize::from(len)].to_vec());
            }
            if let Some(m) = Self::mapping(&s) {
                self.report.mappings.insert([m.0[0], m.0[1], m.0[2]]);
            }
            self.contribute(&s);
            if let Some(d) = self.block_copy(&s, &bytes) {
                self.record(&d, s.irq, &start_key);
                trail = None;
                let count = visits.entry(pc).or_insert(0);
                *count += 1;
                let next = d.state;
                if *count < self.img.run_visits() && n < RUN_STEPS {
                    s = next;
                    continue;
                }
                self.insert(next);
                return;
            }
            self.paged_seed(&s, &bytes);
            if trail.is_none()
                && let Some((cells, words)) = self.irq_word_alternatives(&s, &bytes)
            {
                let at = At {
                    loc: &loc,
                    pc,
                    len,
                    bytes: &bytes,
                };
                for word in words {
                    match eval::run_with_word(&*self.img, &self.facts, &block, &s, cells, word) {
                        Ok(d) => {
                            self.record(&d, s.irq, &start_key);
                            if Self::escapes(&s, &d) {
                                self.unsummarize(s.ctx);
                            } else if !d.dead {
                                for mut next in self.successors(&at, d, None) {
                                    next.tag = Some((next.pc, IRQ_WORD_TAG | word));
                                    next.tag_age = 0;
                                    self.insert(next);
                                }
                            }
                        }
                        Err(need) => {
                            for next in Self::forks(&s, need) {
                                self.insert(next);
                            }
                        }
                    }
                }
                return;
            }
            let pre = s.clone();
            let d = match eval::run(&*self.img, &self.facts, &block, &s) {
                Ok(d) => d,
                Err(need) => {
                    for f in Self::forks(&s, need) {
                        self.insert(f);
                    }
                    return;
                }
            };
            if Self::escapes(&s, &d) {
                self.unsummarize(s.ctx);
                return;
            }
            if d.dead {
                self.record(&d, s.irq, &start_key);
                return;
            }
            self.record(&d, s.irq, &start_key);
            let mut d = d;
            if self.img.entry_stack()
                && bytes.first() == Some(&0x31)
                && (s.ctx == 0 || s.ctx == TOP_CTX)
                && let Some(sp) = d.state.sp()
            {
                d.state.base = sp;
                d.state.ctx = TOP_CTX;
            }
            if d.wrote_flags {
                trail = d.flag_leaf.map(|leaf| Trail {
                    pre,
                    leaf,
                    blocks: vec![block.clone()],
                });
            } else if let Some(t) = &mut trail {
                if t.blocks.len() < TRAIL_MAX {
                    t.blocks.push(block.clone());
                } else {
                    trail = None;
                }
            }
            let at = At {
                loc: &loc,
                pc,
                len,
                bytes: &bytes,
            };
            let next = self.successors(&at, d, trail.as_ref());
            let count = visits.entry(pc).or_insert(0);
            *count += 1;
            if next.len() == 1 && *count < self.img.run_visits() && n < RUN_STEPS {
                let mut it = next.into_iter();
                let Some(x) = it.next() else {
                    return;
                };
                if x.tag != s.tag {
                    trail = None;
                }
                s = x;
                continue;
            }
            for x in next {
                self.insert(x);
            }
            return;
        }
    }

    fn irq_word_alternatives(&self, st: &State, bytes: &[u8]) -> Option<([u16; 2], Vec<u32>)> {
        let [0x2A, lo, hi, 0xE9] = bytes else {
            return None;
        };
        if st.irq
            || !matches!(st.mem.kind, MemKind::Flat)
            || self.img.static_copies()
            || self.img.summaries()
            || self.facts.word_wild
        {
            return None;
        }
        let Byte::Rom(start) = self.img.locate(st, st.pc) else {
            return None;
        };
        let last = start.checked_add(3)?;
        if start / 0x4000 != last / 0x4000
            || (1..=3u16).any(|i| {
                self.img.locate(st, st.pc.wrapping_add(i)) != Byte::Rom(start + u32::from(i))
            })
        {
            return None;
        }
        let addr = u16::from_le_bytes([*lo, *hi]);
        if [addr, addr.wrapping_add(1)]
            .iter()
            .any(|&a| self.img.read_select(a).is_some())
        {
            return None;
        }
        let (Byte::Ram(low), Byte::Ram(high)) = (
            self.img.locate(st, addr),
            self.img.locate(st, addr.wrapping_add(1)),
        ) else {
            return None;
        };
        let sp = st.sp().filter(|&sp| st.in_ram(sp))?;
        if high != low.checked_add(1)?
            || high >= st.ram_cell(sp)
            || [low, high].iter().any(|c| self.facts.bytes.contains_key(c))
            || [low.wrapping_sub(1), high]
                .iter()
                .any(|c| self.facts.words.contains_key(c))
        {
            return None;
        }
        let original = st.ram.get(low)?.k()? | st.ram.get(high)?.k()? << 8;
        let mut words = self.facts.irq_words.get(&low)?.elems()?;
        if words.len() > 16 {
            return None;
        }
        if !words.contains(&original) {
            words.push(original);
        }
        (words.len() > 1).then_some(([low, high], words))
    }

    fn finite_ram_jump_cells(&self, loc: &Loc, st: &State) -> Option<[u16; 3]> {
        let CodeSrc::Ram { bytes } = &loc.src else {
            return None;
        };
        if bytes.first() != Some(&0xC3)
            || st.irq
            || !matches!(st.mem.kind, MemKind::Flat)
            || self.img.summaries()
            || self.facts.word_wild
        {
            return None;
        }
        let low_addr = loc.addr.checked_add(1)?;
        let high_addr = loc.addr.checked_add(2)?;
        if [loc.addr, low_addr, high_addr]
            .into_iter()
            .any(|addr| self.img.read_select(addr).is_some())
        {
            return None;
        }
        let (Byte::Ram(op), Byte::Ram(lo), Byte::Ram(hi)) = (
            self.img.locate(st, loc.addr),
            self.img.locate(st, low_addr),
            self.img.locate(st, high_addr),
        ) else {
            return None;
        };
        if op.checked_add(1)? != lo
            || lo.checked_add(1)? != hi
            || [op, lo, hi]
                .iter()
                .any(|cell| self.facts.irq_cells.contains_key(cell))
            || st.ram.get(op)?.k() != Some(0xC3)
        {
            return None;
        }
        Some([op, lo, hi])
    }

    fn follow_finite_ram_jump(&mut self, loc: &Loc, st: &State, start: &Key) -> bool {
        let Some(cells @ [_, lo, hi]) = self.finite_ram_jump_cells(loc, st) else {
            return false;
        };
        let (cell, values, other) = match (st.ram.get(lo), st.ram.get(hi)) {
            (Some(Abs::S(values)), Some(Abs::K(high))) => (lo, values, *high),
            (Some(Abs::K(low)), Some(Abs::S(values))) => (hi, values, *low),
            _ => return false,
        };
        if values.len() > FETCH_FORKS {
            return false;
        }
        let pc = loc.addr;
        let mut evaluated = Vec::new();
        for &value in values.iter() {
            let (low, high) = if cell == lo {
                (value, other)
            } else {
                (other, value)
            };
            let bytes = [0xC3, low as u8, high as u8];
            let Ok((block, len)) = self.lift(&bytes, u64::from(pc)) else {
                return false;
            };
            let mut local = st.clone();
            local.ram.insert(cell, Abs::K(value));
            let Ok(mut d) = eval::run(&*self.img, &self.facts, &block, &local) else {
                return false;
            };
            let Exit::To(target) = d.exit else {
                return false;
            };
            if d.dead || Self::escapes(st, &d) {
                return false;
            }
            d.reads.extend(cells);
            evaluated.push((bytes, len, d, target));
        }
        let mut out = Vec::new();
        self.finite_jump_readers.insert(start.clone());
        for (bytes, len, d, target) in evaluated {
            self.record(&d, st.irq, start);
            let at = At {
                loc,
                pc,
                len,
                bytes: &bytes,
            };
            self.go(&at, d.state, target, d.flow, true, &mut out);
        }
        for next in out {
            self.insert(next);
        }
        true
    }

    fn follow_opaque_transfer(
        &mut self,
        loc: &Loc,
        transfer: DirectTransfer,
        mut state: State,
        start_key: &Key,
    ) {
        let after = loc.addr.wrapping_add(u16::from(transfer.len));
        let CodeSrc::Ram { bytes } = &loc.src else {
            return;
        };
        let probe = transfer.probe_bytes(bytes, after);
        let probe = &probe[..usize::from(transfer.len)];
        let pc = u64::from(loc.addr);
        let (taken, fallthrough) = if transfer.conditional {
            let Some(d) = self.eval_opaque_transfer(probe, pc, &state, start_key) else {
                return;
            };
            state = d.state;
            state.regs[regs::WZ.index()] = Abs::T;
            state.note(&[regs::WZ.index()], &[], false);
            match d.exit {
                Exit::To(addr) => (addr != u64::from(after), addr == u64::from(after)),
                _ => (true, true),
            }
        } else {
            (true, false)
        };
        if taken {
            if transfer.call {
                self.unresolved(loc.clone(), UnresolvedKind::Call);
                let call_pc = if transfer.conditional { pc | HALF } else { pc };
                if let Some(d) = self.eval_opaque_transfer(probe, call_pc, &state, start_key) {
                    self.resume_opaque_call(d.state, state.reg(regs::SP).clone(), after);
                }
            } else {
                self.unresolved(loc.clone(), UnresolvedKind::Jump);
                self.assume_return(&state);
            }
        }
        if fallthrough {
            state.pc = after;
            self.insert(state);
        }
    }

    fn eval_opaque_transfer(
        &mut self,
        probe: &[u8],
        pc: u64,
        state: &State,
        start_key: &Key,
    ) -> Option<Done> {
        let (block, _) = self.lift(probe, pc).ok()?;
        match eval::run(&*self.img, &self.facts, &block, state) {
            Ok(d) => {
                self.record(&d, state.irq, start_key);
                (!d.dead).then_some(d)
            }
            Err(need) => {
                for f in Self::forks(state, need) {
                    self.insert(f);
                }
                None
            }
        }
    }

    fn resume_opaque_call(&mut self, mut resume: State, caller_sp: Abs, after: u16) {
        resume.regs[regs::SP.index()] = caller_sp;
        let keep = [
            regs::SP,
            regs::IX,
            regs::IY,
            regs::IFF1,
            regs::IFF2,
            regs::IM,
        ];
        let mut clobbered = Vec::new();
        for (i, value) in resume.regs.iter_mut().enumerate() {
            if !keep.iter().any(|reg| reg.index() == i) {
                *value = Abs::T;
                clobbered.push(i);
            }
        }
        resume.regs[regs::EIDELAY.index()] = Abs::K(0);
        resume.note(&clobbered, &[], false);
        resume.pc = after;
        resume.tag = None;
        if let Some(loc) = self.loc_at(&resume, after) {
            self.report.assumed_returns.insert(loc);
        }
        self.insert(resume);
    }

    fn successors(&mut self, at: &At<'_>, d: Done, trail: Option<&Trail>) -> Vec<State> {
        let loc = at.loc;
        let mut out = Vec::new();
        let flow = d.flow;
        let is_summary = !matches!(d.state.ctx, 0 | IRQ_CTX | TOP_CTX);
        if flow == Flow::Return && is_summary && !matches!(d.exit, Exit::Select { .. }) {
            let st = &d.state;
            let same_cells = st.guard.is_some_and(|g| {
                let hi = st.base.wrapping_add(1);
                st.in_ram(st.base)
                    && st.in_ram(hi)
                    && g == [st.ram_cell(st.base), st.ram_cell(hi)]
                    && g.iter().all(|&c| st.ram.get(c) == Some(&Abs::T))
            });
            if same_cells
                && st.sp() == Some(st.base.wrapping_add(2))
                && matches!(d.exit, Exit::Dyn(Abs::T))
            {
                self.return_to_callers(d.state);
            } else {
                if st.sp().is_some_and(|sp| sp != st.base.wrapping_add(2)) {
                    self.unresolved(loc.clone(), UnresolvedKind::StackImbalance);
                }
                self.unsummarize(st.ctx);
            }
            return out;
        }
        match d.exit.clone() {
            Exit::To(t) => self.go(at, d.state, t, flow, false, &mut out),
            Exit::Select {
                taken, not_taken, ..
            } => {
                let groups = trail.and_then(|t| self.replay(t));
                match groups {
                    Some(g) => {
                        for (t, st) in g {
                            self.go(at, st, t, flow, false, &mut out);
                        }
                    }
                    None => {
                        for t in [taken, not_taken] {
                            self.go(at, d.state.clone(), t, flow, false, &mut out);
                        }
                    }
                }
            }
            Exit::Dyn(Abs::S(targets)) => {
                for t in targets.iter() {
                    self.go(at, d.state.clone(), u64::from(*t), flow, true, &mut out);
                }
            }
            Exit::Dyn(_) => {
                let st = d.state;
                let ret = flow == Flow::Return;
                if ret
                    && st.irq
                    && st.calls.is_empty()
                    && st.irq_sp.is_some()
                    && st.sp() == st.irq_sp.map(|s| s.wrapping_add(2))
                {
                    return out;
                }
                let shadow = st.calls.last().copied().filter(|f| {
                    ret && !self.img.summaries() && st.sp() == Some(f.sp.wrapping_add(2))
                });
                match shadow {
                    Some(f) => self.go(at, st, u64::from(f.ret), flow, true, &mut out),
                    None => {
                        let kind = match flow {
                            Flow::Return if st.irq && st.sp().is_none() && self.img.summaries() => {
                                UnresolvedKind::StackSwitch
                            }
                            Flow::Call { .. } => UnresolvedKind::Call,
                            Flow::Return => UnresolvedKind::Return,
                            _ => UnresolvedKind::Jump,
                        };
                        self.unresolved(loc.clone(), kind);
                        self.assume_return(&st);
                    }
                }
            }
        }
        out
    }

    fn go(
        &mut self,
        at: &At<'_>,
        mut st: State,
        target: u64,
        flow: Flow,
        computed: bool,
        out: &mut Vec<State>,
    ) {
        let (pc, len, bytes) = (at.pc, at.len, at.bytes);
        if target & HALF != 0 {
            let Ok((half, _)) = self.lift(bytes, target) else {
                return;
            };
            let mut s = st.clone();
            s.pc = pc;
            let start = s.key();
            match eval::run(&*self.img, &self.facts, &half, &s) {
                Ok(d) => {
                    self.record(&d, s.irq, &start);
                    if Self::escapes(&s, &d) {
                        self.unsummarize(s.ctx);
                    } else {
                        out.extend(self.successors(at, d, None));
                    }
                }
                Err(need) => {
                    for f in Self::forks(&s, need) {
                        self.insert(f);
                    }
                }
            }
            return;
        }
        let t = target as u16;
        let push = matches!(flow, Flow::Call { .. })
            .then(|| {
                st.sp().map(|sp| Frame {
                    ret: pc.wrapping_add(u16::from(len)),
                    sp,
                })
            })
            .flatten();
        if let Some(f) = push
            && self.img.summaries()
            && st.in_ram(f.sp)
            && st.in_ram(f.sp.wrapping_add(1))
            && let Some(mut e) = self.enter(&st, t, f)
        {
            if e.tag.is_some() {
                e.tag_age += 1;
                if computed || e.tag_age > TAG_LIFE {
                    e.tag = None;
                    e.tag_age = 0;
                }
            }
            if let Some(l) = self.loc_at(&e, t) {
                self.report.entries.insert(l);
            }
            out.push(e);
            return;
        }
        st.pc = t;
        st.track_calls(push);
        if let Some((tpc, _)) = st.tag {
            st.tag_age += 1;
            if computed || st.tag_age > TAG_LIFE || (tpc != pc && matches!(flow, Flow::Return)) {
                st.tag = None;
                st.tag_age = 0;
            }
        }
        if (matches!(flow, Flow::Call { .. }) || computed)
            && let Some(l) = self.loc_at(&st, t)
        {
            self.report.entries.insert(l);
        }
        out.push(st);
    }

    /// An `ldir` or `lddr` at `s.pc` with known HL, DE and BC whose bytes are
    /// all known and land in RAM, run to its end in one step. The cells it
    /// fills from the image become code cells; a copy within RAM, such as a
    /// fill, does not make code.
    fn block_copy(&mut self, s: &State, bytes: &[u8]) -> Option<Done> {
        if !self.img.static_copies()
            || *s.reg(regs::IFF1) != Abs::K(0)
            || bytes.len() < 2
            || bytes[0] != 0xED
        {
            return None;
        }
        let step: u16 = match bytes[1] {
            0xB0 => 1,
            0xB8 => 0xFFFF,
            _ => return None,
        };
        let pair = |h: relift_ir::Reg, l: relift_ir::Reg| -> Option<u16> {
            Some((s.reg(h).k()? << 8 | s.reg(l).k()?) as u16)
        };
        let hl = pair(regs::H, regs::L)?;
        let de = pair(regs::D, regs::E)?;
        let bc = pair(regs::B, regs::C)?;
        let n: u32 = if bc == 0 { 0x10000 } else { u32::from(bc) };
        let mut st = s.clone();
        let mut stores = Vec::new();
        let mut reads = Vec::new();
        for i in 0..n {
            let off = (i as u16).wrapping_mul(step);
            let (from, to) = (hl.wrapping_add(off), de.wrapping_add(off));
            let (v, is_code) = match self.img.locate(&st, from) {
                Byte::Rom(o) => (self.img.rom_byte(o), true),
                Byte::Cart(o) => (self.img.cart_byte(o), true),
                Byte::Bios(o) => (self.img.bios_byte(o), true),
                Byte::Value(v) => (v, false),
                Byte::Ram(c) => (read_cell(&st, &self.facts, c, &mut reads).k()? as u8, false),
                Byte::Unknown => return None,
            };
            if self.img.mapper_write(&st, to).is_some() || !st.in_ram(to) {
                return None;
            }
            let c = st.ram_cell(to);
            st.ram.insert(c, Abs::K(u32::from(v)));
            stores.push((c, Abs::K(u32::from(v)), false));
            if is_code {
                Rc::make_mut(&mut st.code_cells).insert(c);
            } else if st.code_cells.contains(&c) {
                Rc::make_mut(&mut st.code_cells).remove(&c);
            }
        }
        let end = |r: u16| r.wrapping_add((n as u16).wrapping_mul(step));
        let (h2, d2) = (end(hl), end(de));
        for (r, v) in [
            (regs::H, h2 >> 8),
            (regs::L, h2 & 0xFF),
            (regs::D, d2 >> 8),
            (regs::E, d2 & 0xFF),
            (regs::B, 0),
            (regs::C, 0),
            (regs::FH, 0),
            (regs::FP, 0),
            (regs::FN, 0),
        ] {
            st.regs[r.index()] = Abs::K(u32::from(v));
        }
        for r in [regs::FX, regs::FY, regs::WZ, regs::R, regs::Q] {
            st.regs[r.index()] = Abs::T;
        }
        st.pc = s.pc.wrapping_add(2);
        let cells: Vec<_> = stores.iter().map(|&(c, _, _)| c).collect();
        let regs = [
            regs::H,
            regs::L,
            regs::D,
            regs::E,
            regs::B,
            regs::C,
            regs::FH,
            regs::FP,
            regs::FN,
            regs::FX,
            regs::FY,
            regs::WZ,
            regs::R,
            regs::Q,
        ]
        .map(relift_ir::Reg::index);
        st.note(&regs, &cells, false);
        if st
            .guard
            .is_some_and(|g| g.iter().any(|c| cells.contains(c)))
        {
            return None;
        }
        Some(Done {
            state: st,
            exit: Exit::To(u64::from(s.pc.wrapping_add(2))),
            flow: Flow::Jump,
            flag_leaf: None,
            wrote_flags: true,
            stores,
            words: Vec::new(),
            reads,
            lost_store: false,
            dead: false,
            hint: None,
            touch: false,
        })
    }

    fn run_trail(&self, t: &Trail, mut st: State) -> Option<Done> {
        let n = t.blocks.len();
        for b in &t.blocks[..n - 1] {
            st = eval::run(&*self.img, &self.facts, b, &st).ok()?.state;
        }
        eval::run(&*self.img, &self.facts, &t.blocks[n - 1], &st)
            .ok()
            .filter(|d| !d.dead)
    }

    fn replay(&self, t: &Trail) -> Option<BTreeMap<u64, State>> {
        let cur = match t.leaf {
            Src::Reg(r) => t.pre.reg(r).clone(),
            Src::Cell(c) => {
                let mut scratch = Vec::new();
                read_cell(&t.pre, &self.facts, c, &mut scratch)
            }
        };
        let elems = cur.elems().unwrap_or_else(|| (0..=255).collect());
        let mut sides: BTreeMap<u64, Vec<u32>> = BTreeMap::new();
        for v in elems {
            let mut st = t.pre.clone();
            force(&mut st, t.leaf, Abs::K(v));
            let d = self.run_trail(t, st)?;
            let Exit::To(to) = d.exit else {
                return None;
            };
            sides.entry(to).or_default().push(v);
        }
        let mut groups: BTreeMap<u64, State> = BTreeMap::new();
        for (to, vals) in sides {
            let mut st = t.pre.clone();
            if vals.len() <= REPLAY_SET_MAX || cur != Abs::T {
                force(&mut st, t.leaf, Abs::of(vals));
            }
            groups.insert(to, self.run_trail(t, st)?.state);
        }
        Some(groups)
    }
}

struct At<'b> {
    loc: &'b Loc,
    pc: u16,
    len: u8,
    bytes: &'b [u8],
}

fn grow(
    facts: &mut HashMap<u16, Abs>,
    growth: &mut HashMap<u16, u16>,
    addr: u16,
    next: &Abs,
) -> bool {
    const GROWTH_MAX: u16 = 16;
    let next = facts
        .get(&addr)
        .map_or_else(|| next.clone(), |old| old.join(next));
    if facts.get(&addr) == Some(&next) {
        return false;
    }
    let count = growth.entry(addr).or_default();
    *count = count.saturating_add(1);
    facts.insert(addr, if *count > GROWTH_MAX { Abs::T } else { next });
    true
}

#[cfg(test)]
mod growth_tests {
    use super::*;

    struct TestMachine;

    impl Machine for TestMachine {
        fn locate(&self, _: &State, addr: u16) -> Byte {
            Byte::Rom(u32::from(addr))
        }

        fn rom_byte(&self, _: u32) -> u8 {
            0
        }

        fn power_on(&self) -> [u32; 4] {
            [0, 1, 2, 0]
        }

        fn mem(&self) -> crate::Mem {
            State::reset([0, 1, 2]).mem
        }
    }

    #[test]
    fn unjoined_reset_replay_coalesces_dependency_updates() {
        let config = Config {
            nmi: false,
            irq: false,
            budget: None,
            join_reset: false,
        };
        let mut driver = Driver::with_image(Box::new(TestMachine), config);
        let key = driver.reset().key();
        driver.reset_key = Some(key.clone());
        driver.requeue(&key);
        driver.requeue(&key);
        assert_eq!(driver.work.len(), 1);
        assert!(matches!(driver.work.pop_front(), Some(Work::Reset)));
        assert!(!driver.keys.contains_key(&key));
    }

    #[test]
    fn a_store_fact_widens_after_sixteen_distinct_changes() {
        let config = Config {
            nmi: false,
            irq: true,
            budget: None,
            join_reset: false,
        };
        let mut driver = Driver::with_image(Box::new(TestMachine), config);
        let state = State::reset([0, 1, 2]);
        let key = state.key();
        let mut done = Done {
            state,
            exit: Exit::To(1),
            flow: Flow::Return,
            flag_leaf: None,
            wrote_flags: false,
            stores: vec![(0xc123, Abs::K(0), true)],
            words: Vec::new(),
            reads: Vec::new(),
            lost_store: false,
            dead: false,
            hint: None,
            touch: false,
        };
        for n in 0..16 {
            done.stores[0].1 = Abs::K(n);
            driver.record(&done, false, &key);
            driver.record(&done, false, &key);
        }
        assert_eq!(driver.facts.cells[&0xc123].elems(), Some((0..16).collect()));
        done.stores[0].1 = Abs::K(16);
        driver.record(&done, false, &key);
        assert_eq!(driver.facts.cells[&0xc123], Abs::T);
    }
}
