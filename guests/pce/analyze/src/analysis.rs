//! The discovery driver: paths of states from the RESET entry and the
//! interrupt entries, merged per address, MPRs, SF2 window and call stack,
//! widened when they grow, and run again when a byte of work RAM they read
//! gains a stored value.

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_cpu_mos6502::{ENTRY, Options, SyncPolicy, Variant, lift_bytes, regs};
use relift_ir::{AddrClass, Block, Flow, IoMap, IoRange};
use relift_pce_formats::{Mapper, System};

use crate::eval::{self, Done, Exit, FRAMES_MAX, Facts, Frame, Key, Mprs, State};
use crate::image::{Byte, Image};
use crate::report::{CodeSrc, FORMS_MAX, Insn, Loc, Report, Site, UnresolvedKind, Vector};
use crate::val::{Abs, SET_MAX};

const KEY_STATES: usize = 12;
const RUN_VISITS: u32 = 256;
const RUN_STEPS: u32 = 1 << 20;
const TRAIL_MAX: usize = 8;
const GROWTH_MAX: u16 = 24;
const FETCH: usize = 8;
const CONTEXTS_MAX: usize = 32;
const SPLIT_MAX: usize = 64;

/// What discovery works on and may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// The card's mapper.
    pub mapper: Mapper,
    /// The console.
    pub system: System,
    /// Instructions evaluated at most.
    pub budget: u64,
}

impl Config {
    /// A card with `mapper` on `system`, with the default budget.
    #[must_use]
    pub fn new(mapper: Mapper, system: System) -> Config {
        Config {
            mapper,
            system,
            budget: 5_000_000,
        }
    }
}

/// The address map of a PC Engine after the MMU ([`io_map_for`] of
/// [`System::Pce`]).
#[must_use]
pub fn io_map() -> IoMap {
    io_map_for(System::Pce)
}

/// The address map of `system` after the MMU. ROM banks `$00-$7F` read
/// as memory and write to the device (the SF2 window register; any other
/// write is dropped), as does every bank no device or memory holds
/// (`$80-$F7`, `$FC-$FE`: writes dropped, reads `$FF`, which is what
/// memory holds there). Work RAM is memory: 8 KiB at `$1F0000` on a PC
/// Engine, whose mirrors in banks `$F9-$FB` reach the device, and 32 KiB
/// on the SuperGrafx. The I/O page `$1FE000-$1FFFFF` is the device.
#[must_use]
pub fn io_map_for(system: System) -> IoMap {
    let ram_end = match system {
        System::SuperGrafx => 0x1F7FFF,
        System::Pce => 0x1F1FFF,
    };
    IoMap {
        ranges: vec![
            IoRange {
                first: 0x00_0000,
                last: 0x0F_FFFF,
                read: AddrClass::Memory,
                write: AddrClass::Device,
            },
            IoRange {
                first: 0x1F_0000,
                last: ram_end,
                read: AddrClass::Memory,
                write: AddrClass::Memory,
            },
            IoRange {
                first: 0x10_0000,
                last: 0x1F_FFFF,
                read: AddrClass::Device,
                write: AddrClass::Device,
            },
        ],
        default: AddrClass::Memory,
    }
}

/// The lift options discovery and the guest share, for a PC Engine
/// ([`options_for`] of [`System::Pce`]).
#[must_use]
pub fn options() -> Options {
    options_for(System::Pce)
}

/// The lift options discovery and the guest share for `system`.
#[must_use]
pub fn options_for(system: System) -> Options {
    Options {
        map: io_map_for(system),
        sync: SyncPolicy::IoStores,
        variant: Variant::HuC6280,
    }
}

/// Discovers the code of the normalized HuCard image `rom` from RESET.
/// MPR7 is bank 0 at power-on and every other MPR is unknown; the SF2
/// window starts at 0. The interrupt entries run with every MPR context a
/// path reached with interrupts enabled.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    let mut d = Driver::new(Image::new(rom, config.mapper, config.system), config);
    let window = if config.mapper == Mapper::StreetFighter2 {
        Abs::K(0)
    } else {
        Abs::T
    };
    let st = State::unknown(0, window);
    d.root(Vector::Reset, st);
    d.drain();
    d.report.stats.keys = d.keys.len();
    d.report
}

type Lifted = Option<(Rc<Block>, u8)>;

#[derive(Default)]
struct Slot {
    states: Vec<State>,
    widened: Option<State>,
}

struct Trail {
    pre: State,
    blocks: Vec<Rc<Block>>,
}

struct Driver<'a> {
    img: Image<'a>,
    config: Config,
    opts: Options,
    lifted: HashMap<(u64, [u8; FETCH]), Lifted>,
    keys: HashMap<Key, Slot>,
    work: VecDeque<State>,
    facts: Facts,
    growth: HashMap<u32, u16>,
    readers: HashMap<u32, HashSet<Key>>,
    contexts: BTreeSet<(Mprs, Option<u8>)>,
    report: Report,
}

fn page_mask(pc: u64) -> u16 {
    (pc & 0xFFFF) as u16
}

impl<'a> Driver<'a> {
    fn new(img: Image<'a>, config: Config) -> Driver<'a> {
        Driver {
            img,
            config,
            opts: options_for(config.system),
            lifted: HashMap::new(),
            keys: HashMap::new(),
            work: VecDeque::new(),
            facts: Facts::default(),
            growth: HashMap::new(),
            readers: HashMap::new(),
            contexts: BTreeSet::new(),
            report: Report::default(),
        }
    }

    fn site(st: &State, logical: u16) -> Site {
        Site {
            logical,
            phys: st.phys(logical),
            mprs: st.mprs(),
        }
    }

    fn loc_at(&self, st: &State, logical: u16) -> Option<Loc> {
        let phys = st.phys(logical)?;
        let src = match self.img.locate(phys, st.win()) {
            Byte::Rom(offset) => CodeSrc::Rom { offset },
            Byte::Ram(_) => CodeSrc::Ram { bytes: Vec::new() },
            Byte::Open | Byte::Device | Byte::Window => return None,
        };
        Some(Loc { phys, logical, src })
    }

    fn root(&mut self, v: Vector, mut st: State) {
        st.regs[regs::PC.index()] = Abs::T;
        st.irq = v != Vector::Reset;
        let Some((block, _)) = self.lift(&[], ENTRY + v.entry() as u64) else {
            return;
        };
        let d = eval::run(&self.img, &self.facts, &block, &st);
        let start = st.key();
        self.record(&d, &start);
        let mut s = d.state;
        let Exit::To(t) = d.exit else {
            let site = Self::site(&s, v.addr());
            self.unresolved(site, UnresolvedKind::Vector);
            return;
        };
        let t = (t & 0xFFFF) as u16;
        s.pc = u64::from(t);
        s.frames.clear();
        if let Some(l) = self.loc_at(&s, t) {
            let ctx = st.mprs();
            self.report
                .vectors
                .entry(v)
                .or_default()
                .insert((l.clone(), ctx));
            self.report.entries.insert(l);
        }
        self.insert(s);
    }

    fn contribute(&mut self, st: &State) {
        if st.irq || st.pc > 0xFFFF || st.reg(regs::FI) != &Abs::K(0) {
            return;
        }
        if self.contexts.len() >= CONTEXTS_MAX {
            return;
        }
        let ctx = (st.mprs(), st.win());
        if !self.contexts.insert(ctx) {
            return;
        }
        for v in [Vector::Irq1, Vector::Timer, Vector::Irq2, Vector::Nmi] {
            let mut s = State::unknown(0, st.window.clone());
            for r in regs::MPR {
                s.regs[r.index()] = st.reg(r).clone();
            }
            self.root(v, s);
        }
    }

    fn drain(&mut self) {
        while let Some(s) = self.work.pop_front() {
            if self.report.stats.steps >= self.config.budget {
                self.report.stats.truncated = true;
                return;
            }
            self.report.stats.runs += 1;
            self.path(s);
        }
    }

    fn insert(&mut self, mut s: State) {
        if s.frames.len() > FRAMES_MAX {
            let cut = s.frames.len() - FRAMES_MAX;
            s.frames.drain(..cut);
            s.cut = true;
        }
        let key = s.key();
        let slot = self.keys.entry(key).or_default();
        if let Some(w) = &slot.widened {
            let n = w.widen(&s);
            if &n != w {
                slot.widened = Some(n.clone());
                self.work.push_back(n);
            }
            return;
        }
        if slot.states.contains(&s) {
            return;
        }
        if slot.states.len() < KEY_STATES {
            slot.states.push(s.clone());
            self.work.push_back(s);
            return;
        }
        let w = slot.states.iter().fold(s, |acc, x| acc.widen(x));
        slot.states.clear();
        slot.widened = Some(w.clone());
        self.work.push_back(w);
    }

    fn requeue(&mut self, key: &Key) {
        if let Some(slot) = self.keys.get(key) {
            for s in slot.states.iter().chain(&slot.widened) {
                self.work.push_back(s.clone());
            }
        }
    }

    fn fetch(&self, st: &State, pc: u16) -> Result<(Loc, Vec<u8>), UnresolvedKind> {
        let phys = st.phys(pc).ok_or(UnresolvedKind::BankUnknown)?;
        let win = st.win();
        let mut bytes = Vec::with_capacity(FETCH);
        let first = self.img.locate(phys, win);
        for i in 0..FETCH as u16 {
            let Some(a) = st.phys(pc.wrapping_add(i)) else {
                break;
            };
            let b = match self.img.locate(a, win) {
                Byte::Rom(off) => Some(self.img.rom()[off as usize]),
                Byte::Open => Some(0xFF),
                Byte::Ram(_) => {
                    let mut scratch = Vec::new();
                    eval::byte_in(&self.img, &self.facts, &st.mem, win, a, &mut scratch)
                        .k()
                        .map(|v| v as u8)
                }
                Byte::Device | Byte::Window => None,
            };
            match b {
                Some(b) => bytes.push(b),
                None => break,
            }
        }
        let src = match first {
            Byte::Rom(offset) => CodeSrc::Rom { offset },
            Byte::Ram(_) if bytes.is_empty() => return Err(UnresolvedKind::RamUnknown),
            Byte::Ram(_) => CodeSrc::Ram { bytes: Vec::new() },
            Byte::Window => return Err(UnresolvedKind::WindowUnknown),
            Byte::Open | Byte::Device => return Err(UnresolvedKind::Unmapped),
        };
        Ok((
            Loc {
                phys,
                logical: pc,
                src,
            },
            bytes,
        ))
    }

    fn lift(&mut self, bytes: &[u8], pc: u64) -> Lifted {
        let mut w = [0u8; FETCH];
        let n = bytes.len().min(FETCH);
        w[..n].copy_from_slice(&bytes[..n]);
        if let Some(l) = self.lifted.get(&(pc | (n as u64) << 40, w)) {
            return l.clone();
        }
        let l = lift_bytes(bytes, pc, &self.opts)
            .ok()
            .map(|l| (Rc::new(l.block), l.len as u8));
        self.lifted.insert((pc | (n as u64) << 40, w), l.clone());
        l
    }

    fn unresolved(&mut self, site: Site, kind: UnresolvedKind) {
        self.report.unresolved.entry(site).or_default().insert(kind);
    }

    fn record(&mut self, d: &Done, start: &Key) {
        let mut dirty = Vec::new();
        for (a, v) in &d.stores {
            let maps: &mut [&mut HashMap<u32, Abs>] = if d.state.irq {
                &mut [&mut self.facts.all, &mut self.facts.irq]
            } else {
                &mut [&mut self.facts.all]
            };
            for m in maps.iter_mut() {
                let next = m.get(a).map_or_else(|| v.clone(), |old| old.join(v));
                if m.get(a) == Some(&next) {
                    continue;
                }
                let n = self.growth.entry(*a).or_default();
                *n = n.saturating_add(1);
                m.insert(*a, if *n > GROWTH_MAX { Abs::T } else { next });
                dirty.push(*a);
            }
        }
        for a in &d.reads {
            self.readers.entry(*a).or_default().insert(start.clone());
        }
        dirty.sort_unstable();
        dirty.dedup();
        for a in dirty {
            let keys: Vec<Key> = self
                .readers
                .get(&a)
                .map(|k| k.iter().cloned().collect())
                .unwrap_or_default();
            for k in keys {
                self.requeue(&k);
            }
        }
    }

    fn return_to_caller(st: &State, out: &mut Vec<State>) {
        let mut s = st.clone();
        let Some(f) = s.frames.pop() else {
            return;
        };
        for r in [
            regs::A,
            regs::X,
            regs::Y,
            regs::FN,
            regs::FV,
            regs::FZ,
            regs::FC,
        ] {
            s.regs[r.index()] = Abs::T;
        }
        s.regs[regs::S.index()] =
            f.sp.map_or(Abs::T, |v| Abs::K(u64::from(v.wrapping_add(2))));
        s.pc = u64::from(f.ret);
        out.push(s);
    }

    fn note(&mut self, loc: &Loc, len: u8, st: &State) {
        let insn = self
            .report
            .instructions
            .entry(loc.clone())
            .or_insert_with(|| Insn {
                len,
                ..Insn::default()
            });
        let m = st.mprs();
        if !insn.forms.contains(&m) {
            if insn.forms.len() < FORMS_MAX {
                insn.forms.insert(m);
            } else {
                insn.more = true;
            }
        }
        if loc.phys < 0x10_0000
            && (loc.phys >> 13) >= 0x40
            && self.img.mapper() == Mapper::StreetFighter2
            && let Some(w) = st.win()
        {
            self.report.windows.insert(w);
        }
    }

    fn run_split(&self, block: &Block, st: &State) -> Option<Vec<Done>> {
        for (leaf, _) in eval::leaves(block) {
            let Some(vals) = st.reg(leaf).elems() else {
                continue;
            };
            if vals.len() < 2 || vals.len() > SPLIT_MAX {
                continue;
            }
            let mut out = Vec::new();
            for v in vals {
                let mut s = st.clone();
                s.regs[leaf.index()] = Abs::K(v);
                out.push(eval::run(&self.img, &self.facts, block, &s));
            }
            return Some(out);
        }
        None
    }

    fn path(&mut self, start: State) {
        let start_key = start.key();
        let mut s = start;
        let mut trail: Option<Trail> = None;
        let mut visits: HashMap<u64, u32> = HashMap::new();
        let mut n = 0u32;
        loop {
            self.report.stats.steps += 1;
            n += 1;
            let pc = s.pc;
            let logical = page_mask(pc);
            let (loc, bytes) = match self.fetch(&s, logical) {
                Ok(x) => x,
                Err(kind) => {
                    self.unresolved(Self::site(&s, logical), kind);
                    let mut out = Vec::new();
                    Self::return_to_caller(&s, &mut out);
                    for x in out {
                        self.insert(x);
                    }
                    return;
                }
            };
            let Some((block, len)) = self.lift(&bytes, pc) else {
                self.unresolved(Self::site(&s, logical), UnresolvedKind::Lift);
                return;
            };
            let loc = match loc.src {
                CodeSrc::Ram { .. } => Loc {
                    src: CodeSrc::Ram {
                        bytes: bytes[..usize::from(len).min(bytes.len())].to_vec(),
                    },
                    ..loc
                },
                CodeSrc::Rom { .. } => loc,
            };
            if pc <= 0xFFFF {
                self.note(&loc, len, &s);
            }
            self.contribute(&s);
            let pre = s.clone();
            let d = eval::run(&self.img, &self.facts, &block, &s);
            let splits = match d.exit {
                Exit::Dyn(_) => self.run_split(&block, &s),
                _ => None,
            };
            let mut next = Vec::new();
            match splits {
                Some(ds) => {
                    self.report.stats.split += 1;
                    trail = None;
                    for d in ds {
                        self.record(&d, &start_key);
                        let r = self.successors(&loc, d, None, true);
                        next.extend(r);
                    }
                }
                None => {
                    self.record(&d, &start_key);
                    if d.wrote_flags {
                        trail = Some(Trail {
                            pre,
                            blocks: vec![block.clone()],
                        });
                    } else if let Some(t) = &mut trail {
                        if t.blocks.len() < TRAIL_MAX {
                            t.blocks.push(block.clone());
                        } else {
                            trail = None;
                        }
                    }
                    next = self.successors(&loc, d, trail.as_ref(), false);
                }
            }
            let count = visits.entry(pc).or_insert(0);
            *count += 1;
            if next.len() == 1 && *count < RUN_VISITS && n < RUN_STEPS {
                let Some(x) = next.into_iter().next() else {
                    return;
                };
                let fall = page_mask(pc).wrapping_add(u16::from(len));
                if x.pc != u64::from(fall) && x.pc <= 0xFFFF {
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

    fn successors(
        &mut self,
        loc: &Loc,
        d: Done,
        trail: Option<&Trail>,
        computed: bool,
    ) -> Vec<State> {
        let mut out = Vec::new();
        let flow = d.flow;
        let st = d.state;
        let site = Self::site(&st, loc.logical);
        match d.exit {
            Exit::To(t) => self.go(st, t, flow, computed, &mut out),
            Exit::Select { taken, not_taken } => {
                match trail.and_then(|t| self.bounds(t, &[taken, not_taken])) {
                    Some(sides) => {
                        self.report.stats.bounded += 1;
                        for (t, s) in sides {
                            self.go(s, t, flow, false, &mut out);
                        }
                    }
                    None => {
                        for t in [taken, not_taken] {
                            self.go(st.clone(), t, flow, false, &mut out);
                        }
                    }
                }
            }
            Exit::Dyn(Abs::S(ts)) => {
                for t in ts.iter() {
                    self.go(st.clone(), *t, flow, true, &mut out);
                }
            }
            Exit::Dyn(_) => match flow {
                Flow::Return => {
                    if st.frames.is_empty() {
                        if !(st.irq && !st.cut) {
                            self.unresolved(site, UnresolvedKind::Return);
                        }
                    } else if let Some(f) = st.frames.last().copied() {
                        let mut s = st;
                        s.frames.pop();
                        s.pc = u64::from(f.ret);
                        out.push(s);
                    }
                }
                Flow::Call { ret } => {
                    self.unresolved(site, UnresolvedKind::Call);
                    let mut s = st;
                    for r in [
                        regs::A,
                        regs::X,
                        regs::Y,
                        regs::FN,
                        regs::FV,
                        regs::FZ,
                        regs::FC,
                    ] {
                        s.regs[r.index()] = Abs::T;
                    }
                    s.pc = ret & 0xFFFF;
                    out.push(s);
                }
                Flow::Jump | Flow::Trap(_) => {
                    self.unresolved(site, UnresolvedKind::Jump);
                    Self::return_to_caller(&st, &mut out);
                }
            },
        }
        out
    }

    fn go(&mut self, mut st: State, target: u64, flow: Flow, computed: bool, out: &mut Vec<State>) {
        if target > 0xFFFF {
            st.pc = target;
            out.push(st);
            return;
        }
        let t = target as u16;
        match flow {
            Flow::Call { ret } => {
                let ret = (ret & 0xFFFF) as u16;
                let sp = st.reg(regs::S).k().map(|v| v as u8);
                match st.frames.iter().position(|f| f.ret == ret) {
                    Some(i) => {
                        st.frames.truncate(i + 1);
                        st.frames[i].sp = None;
                    }
                    None => st.frames.push(Frame { ret, sp }),
                }
                if let Some(l) = self.loc_at(&st, t) {
                    self.report.entries.insert(l);
                }
            }
            Flow::Return => {
                if let Some(i) = st.frames.iter().rposition(|f| f.ret == t) {
                    st.frames.truncate(i);
                }
            }
            Flow::Jump | Flow::Trap(_) => {
                if computed && let Some(l) = self.loc_at(&st, t) {
                    self.report.entries.insert(l);
                }
            }
        }
        st.pc = u64::from(t);
        out.push(st);
    }

    fn run_trail(&self, t: &Trail, mut st: State) -> Option<Done> {
        let n = t.blocks.len();
        for b in &t.blocks[..n - 1] {
            let d = eval::run(&self.img, &self.facts, b, &st);
            let Exit::To(next) = d.exit else {
                return None;
            };
            st = d.state;
            st.pc = next;
        }
        Some(eval::run(&self.img, &self.facts, &t.blocks[n - 1], &st))
    }

    fn bounds(&self, t: &Trail, sides: &[u64]) -> Option<BTreeMap<u64, State>> {
        let first = t.blocks.first()?;
        let mut consts: Vec<u64> = t.blocks.iter().flat_map(|b| eval::constants(b)).collect();
        consts.sort_unstable();
        consts.dedup();
        for (leaf, width) in eval::leaves(first) {
            if t.pre.reg(leaf).elems().is_some() {
                continue;
            }
            let m = (1u64 << width.bits().min(63)) - 1;
            let mut points: Vec<u64> = vec![0, m];
            for c in &consts {
                let c = c & m;
                points.extend([c.wrapping_sub(1) & m, c, (c + 1) & m]);
            }
            points.sort_unstable();
            points.dedup();
            let side_of = |v: u64| -> Option<u64> {
                let mut s = t.pre.clone();
                s.regs[leaf.index()] = Abs::K(v);
                match self.run_trail(t, s)?.exit {
                    Exit::To(x) if sides.contains(&x) => Some(x),
                    _ => None,
                }
            };
            let outcomes: Option<Vec<u64>> = points.iter().map(|p| side_of(*p)).collect();
            let Some(outcomes) = outcomes else {
                continue;
            };
            let mut ranges: BTreeMap<u64, Vec<(u64, u64)>> = BTreeMap::new();
            let mut ok = true;
            for i in 0..points.len() {
                ranges
                    .entry(outcomes[i])
                    .or_default()
                    .push((points[i], points[i]));
                if i + 1 < points.len() && points[i + 1] > points[i] + 1 {
                    if outcomes[i] != outcomes[i + 1] {
                        ok = false;
                        break;
                    }
                    ranges
                        .entry(outcomes[i])
                        .or_default()
                        .push((points[i] + 1, points[i + 1] - 1));
                }
            }
            if !ok || ranges.len() < 2 {
                continue;
            }
            let mut out = BTreeMap::new();
            for (side, rs) in ranges {
                let size: u64 = rs.iter().map(|(a, b)| b - a + 1).sum();
                let mut s = t.pre.clone();
                if size <= SET_MAX as u64 {
                    s.regs[leaf.index()] = Abs::of(rs.iter().flat_map(|(a, b)| *a..=*b));
                }
                let d = self.run_trail(t, s)?;
                out.insert(side, d.state);
            }
            return Some(out);
        }
        None
    }
}
