//! The discovery driver: paths of states from the roots, merged per
//! address and call stack, widened when they grow, and run again when a
//! byte of RAM they read gains a stored value.

use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_cpu_s1c88::{HALF, Options, SyncPolicy, lift_bytes, logical, physical, regs};
use relift_ir::{Block, Flow, IoMap};
use relift_pokemini_formats::Vector;

use crate::eval::{self, Done, Exit, FRAMES_MAX, Facts, Frame, Key, ROOT_STACK, State};
use crate::image::{BOOT_SP, Byte, Image, SLOTS, slot};
use crate::report::{CodeSrc, Loc, Report, UnresolvedKind};
use crate::val::{Abs, SET_MAX};

const KEY_STATES: usize = 12;
const RUN_VISITS: u32 = 256;
const RUN_STEPS: u32 = 1 << 20;
const TRAIL_MAX: usize = 8;
const GROWTH_MAX: u16 = 24;
const FETCH: usize = 4;
const PUSHED: u32 = 3;

/// What discovery may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Instructions evaluated at most.
    pub budget: u64,
    /// A block address whose states [`Report::watched`] records, for
    /// debugging.
    pub watch: Option<u32>,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            budget: 5_000_000,
            watch: None,
        }
    }
}

/// The address map of the console: the I/O registers and the open bus
/// above the cartridge window are devices, the rest is memory.
#[must_use]
pub fn io_map() -> IoMap {
    use relift_ir::{AddrClass, IoRange};
    let dev = |first: u64, last: u64| IoRange {
        first,
        last,
        read: AddrClass::Device,
        write: AddrClass::Device,
    };
    IoMap {
        ranges: vec![dev(0x2000, 0x20FF), dev(0x20_0000, 0xFF_FFFF)],
        default: AddrClass::Memory,
    }
}

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
    }
}

/// Discovers the code of the cartridge image `rom` from its vector slots:
/// the reset slot and every other slot that is not blank.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    let img = Image::new(rom);
    let mut roots = Vec::new();
    let mut slots = BTreeMap::new();
    for index in 0..SLOTS {
        let addr = slot(index);
        let mut code = [0u8; 6];
        for (i, c) in code.iter_mut().enumerate() {
            *c = img.fixed(addr + i as u32).unwrap_or(0xFF);
        }
        let v = Vector { index, addr, code };
        if index == 0 || !v.is_blank() {
            slots.insert(index, addr);
            roots.push(addr);
        }
    }
    let mut r = analyze_from(rom, &roots, config);
    r.slots = slots;
    r
}

/// [`analyze`] from the block addresses `roots`; the first runs with the
/// state the BIOS leaves at reset (the page registers 0, decimal and
/// unpacked arithmetic off as the CPU's reset leaves them, the stack at the
/// top of RAM), the others as interrupt handlers, whose D and U flags are
/// those of the code they interrupt.
#[must_use]
pub fn analyze_from(rom: &[u8], roots: &[u32], config: Config) -> Report {
    let mut d = Driver::new(Image::new(rom), config);
    for (i, r) in roots.iter().enumerate() {
        if i == 0 {
            let mut s = State::unknown(u64::from(*r), BOOT_SP);
            for p in [regs::EP, regs::XP, regs::YP, regs::FD, regs::FU] {
                s.regs[p.index()] = Abs::K(0);
            }
            d.roots.insert(*r);
            d.report.entries.insert(*r);
            d.insert(s);
        } else {
            d.root(*r);
        }
    }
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

/// Where a successor comes from: the block's location, its entry state and
/// how it left.
#[derive(Clone, Copy)]
struct Step<'a> {
    loc: &'a Loc,
    pre: &'a State,
    flow: Flow,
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
    roots: HashSet<u32>,
    report: Report,
}

impl<'a> Driver<'a> {
    fn new(img: Image<'a>, config: Config) -> Driver<'a> {
        Driver {
            img,
            config,
            opts: options(),
            lifted: HashMap::new(),
            keys: HashMap::new(),
            work: VecDeque::new(),
            facts: Facts::default(),
            growth: HashMap::new(),
            readers: HashMap::new(),
            roots: HashSet::new(),
            report: Report::default(),
        }
    }

    fn root(&mut self, at: u32) {
        let at = at & 0xFF_FFFF;
        if Image::in_bios(u64::from(at)) || !self.roots.insert(at) {
            return;
        }
        self.report.entries.insert(at);
        let mut s = State::unknown(u64::from(at), ROOT_STACK);
        s.irq = true;
        self.insert(s);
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

    fn fetch(&self, st: &State, phys: u32) -> Result<(CodeSrc, Vec<u8>), UnresolvedKind> {
        match self.img.locate(phys) {
            Byte::Cart(_) => Ok((
                CodeSrc::Rom,
                (0..FETCH as u32)
                    .map(|i| self.img.fixed(phys + i).unwrap_or(0xFF))
                    .collect(),
            )),
            Byte::Ram => {
                let mut bytes = Vec::new();
                let mut scratch = Vec::new();
                for i in 0..FETCH as u32 {
                    match eval::read_byte(&self.img, &self.facts, st, phys + i, &mut scratch) {
                        Abs::K(v) => bytes.push(v as u8),
                        _ => break,
                    }
                }
                if bytes.is_empty() {
                    Err(UnresolvedKind::RamUnknown)
                } else {
                    Ok((CodeSrc::Ram { bytes: Vec::new() }, bytes))
                }
            }
            Byte::Bios | Byte::Device => Err(UnresolvedKind::Unmapped),
        }
    }

    fn lift(&mut self, bytes: &[u8], pc: u64) -> Lifted {
        let mut w = [0u8; FETCH];
        w[..bytes.len().min(FETCH)].copy_from_slice(&bytes[..bytes.len().min(FETCH)]);
        if let Some(l) = self.lifted.get(&(pc, w)) {
            return l.clone();
        }
        let l = lift_bytes(bytes, pc, &self.opts)
            .ok()
            .map(|l| (Rc::new(l.block), l.len as u8));
        self.lifted.insert((pc, w), l.clone());
        l
    }

    fn unresolved(&mut self, loc: Loc, kind: UnresolvedKind) {
        self.report.unresolved.entry(loc).or_default().insert(kind);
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

    /// The state after a call returns without its callee being followed:
    /// the stack and the code banks as the call found them, the data
    /// registers and flags unknown (the page registers kept across the
    /// BIOS, whose HLE leaves them).
    fn clobbered(st: &State, sp: Option<u32>, cb: Abs, bios: bool) -> State {
        let mut s = st.clone();
        for r in [regs::BA, regs::HL, regs::IX, regs::IY] {
            s.regs[r.index()] = Abs::T;
        }
        if !bios {
            for r in [regs::BR, regs::EP, regs::XP, regs::YP] {
                s.regs[r.index()] = Abs::T;
            }
        }
        for r in &mut s.regs[regs::FZ.index()..=regs::FN.index()] {
            *r = Abs::T;
        }
        s.regs[regs::SP.index()] = sp.map_or(Abs::T, |v| Abs::K(u64::from(v & 0xFFFF)));
        s.regs[regs::CB.index()] = cb.clone();
        s.regs[regs::NB.index()] = cb;
        s
    }

    fn pushed_cb(&self, st: &State, sp: Option<u32>) -> Abs {
        let Some(sp) = sp else {
            return Abs::T;
        };
        let mut scratch = Vec::new();
        eval::read_byte(
            &self.img,
            &self.facts,
            st,
            (sp + PUSHED - 1) & 0xFFFF,
            &mut scratch,
        )
        .masked(0xFF)
    }

    fn return_to_caller(&mut self, st: &State, bios: bool, out: &mut Vec<State>) {
        let mut s = st.clone();
        let Some(f) = s.frames.pop() else {
            return;
        };
        let cb = self.pushed_cb(&s, f.sp);
        let mut n = Self::clobbered(&s, f.sp.map(|v| v.wrapping_add(PUSHED)), cb, bios);
        n.pc = u64::from(f.ret);
        out.push(n);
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
            let addr = (pc & 0xFF_FFFF) as u32;
            let phys = physical(pc);
            if Image::in_bios(pc) {
                self.report.bios_exits.insert(phys);
                let mut out = Vec::new();
                self.return_to_caller(&s, true, &mut out);
                for x in out {
                    self.insert(x);
                }
                return;
            }
            let (src, bytes) = match self.fetch(&s, phys) {
                Ok(x) => x,
                Err(kind) => {
                    self.unresolved(Loc::rom(addr), kind);
                    let mut out = Vec::new();
                    self.return_to_caller(&s, false, &mut out);
                    for x in out {
                        self.insert(x);
                    }
                    return;
                }
            };
            let Some((block, len)) = self.lift(&bytes, pc) else {
                let src = match src {
                    CodeSrc::Ram { .. } => CodeSrc::Ram {
                        bytes: bytes.clone(),
                    },
                    o => o,
                };
                self.unresolved(Loc { addr, src }, UnresolvedKind::Lift);
                return;
            };
            let loc = Loc {
                addr,
                src: match src {
                    CodeSrc::Ram { .. } => CodeSrc::Ram {
                        bytes: bytes[..usize::from(len).min(bytes.len())].to_vec(),
                    },
                    o => o,
                },
            };
            if pc & HALF == 0 {
                self.report.instructions.insert(loc.clone(), len);
            }
            if self.config.watch == Some(addr) && self.report.watched.len() < 64 {
                let mut line = format!(
                    "{pc:x} frames {:x?}",
                    s.frames.iter().map(|f| f.ret).collect::<Vec<_>>()
                );
                for (i, d) in regs::DECLS.iter().enumerate().take(11) {
                    line.push_str(&format!(" {}={:x?}", d.name, s.regs[i]));
                }
                self.report.watched.push(line);
            }
            let pre = s.clone();
            let d = eval::run_split(&self.img, &self.facts, &self.opts.map, &block, &s);
            self.record(&d, &start_key);
            if d.wrote_flags {
                trail = Some(Trail {
                    pre: pre.clone(),
                    blocks: vec![block.clone()],
                });
            } else if let Some(t) = &mut trail {
                if t.blocks.len() < TRAIL_MAX {
                    t.blocks.push(block.clone());
                } else {
                    trail = None;
                }
            }
            let next = self.successors(&loc, &pre, d, trail.as_ref());
            let count = visits.entry(pc).or_insert(0);
            *count += 1;
            if next.len() == 1 && *count < RUN_VISITS && n < RUN_STEPS {
                let Some(x) = next.into_iter().next() else {
                    return;
                };
                if x.pc != pc.wrapping_add(u64::from(len)) && x.pc & HALF == 0 {
                    trail = None;
                }
                self.report
                    .preds
                    .entry((x.pc & 0xFF_FFFF) as u32)
                    .or_insert(addr);
                s = x;
                continue;
            }
            for x in next {
                self.report
                    .preds
                    .entry((x.pc & 0xFF_FFFF) as u32)
                    .or_insert(addr);
                self.insert(x);
            }
            return;
        }
    }

    fn bios_return(&mut self, loc: &Loc, pre: &State, st: &State, ret: u64, out: &mut Vec<State>) {
        self.report.bios_calls.insert(loc.addr);
        let cb = pre.reg(regs::CB).clone();
        let mut s = Self::clobbered(st, pre.sp(), cb, true);
        s.pc = ret & 0xFF_FFFF;
        out.push(s);
    }

    fn successors(&mut self, loc: &Loc, pre: &State, d: Done, trail: Option<&Trail>) -> Vec<State> {
        let mut out = Vec::new();
        let flow = d.flow;
        let st = d.state;
        match d.exit {
            Exit::To(t) => self.go(&Step { loc, pre, flow }, st, t, false, &mut out),
            Exit::Select { taken, not_taken } => {
                match trail.and_then(|t| self.bounds(t, &[taken, not_taken])) {
                    Some(sides) => {
                        self.report.stats.bounded += 1;
                        for (t, s) in sides {
                            self.go(&Step { loc, pre, flow }, s, t, false, &mut out);
                        }
                    }
                    None => {
                        for t in [taken, not_taken] {
                            self.go(&Step { loc, pre, flow }, st.clone(), t, false, &mut out);
                        }
                    }
                }
            }
            Exit::Dyn(Abs::S(ts)) => {
                for t in ts.iter() {
                    self.go(&Step { loc, pre, flow }, st.clone(), *t, true, &mut out);
                }
            }
            Exit::Dyn(t) if in_bios_bits(&t) => match flow {
                Flow::Call { ret } => self.bios_return(loc, pre, &st, ret, &mut out),
                _ => {
                    self.report.bios_calls.insert(loc.addr);
                    self.return_to_caller(&st, true, &mut out);
                }
            },
            Exit::Dyn(t) => {
                let bank = unknown_bank(&t);
                match flow {
                    Flow::Return => {
                        let (m, b) = t.known();
                        let fits = |r: u32| (u64::from(r) ^ b) & m & 0xFF_FFFF == 0;
                        let clobbered = st.frames.last().is_some_and(|f| {
                            f.sp.is_some()
                                && st.sp() == f.sp.map(|v| v.wrapping_add(PUSHED))
                                && m & 0xFF_FFFF == 0
                        });
                        if clobbered || st.frames.last().is_some_and(|f| !fits(f.ret)) {
                            self.unresolved(loc.clone(), UnresolvedKind::Return);
                        } else if let Some(f) = st.frames.last().copied() {
                            let mut s = st;
                            s.frames.pop();
                            s.pc = u64::from(f.ret);
                            out.push(s);
                        } else if st.cut || !st.irq {
                            self.unresolved(loc.clone(), UnresolvedKind::Return);
                        }
                    }
                    Flow::Call { ret } => {
                        let kind = if bank {
                            UnresolvedKind::Bank
                        } else {
                            UnresolvedKind::Call
                        };
                        self.unresolved(loc.clone(), kind);
                        let cb = pre.reg(regs::CB).clone();
                        let mut s = Self::clobbered(&st, pre.sp(), cb, false);
                        s.pc = ret & 0xFF_FFFF;
                        out.push(s);
                    }
                    Flow::Jump | Flow::Trap(_) => {
                        let kind = if bank {
                            UnresolvedKind::Bank
                        } else {
                            UnresolvedKind::Jump
                        };
                        self.unresolved(loc.clone(), kind);
                        self.return_to_caller(&st, false, &mut out);
                    }
                }
            }
        }
        out
    }

    fn go(
        &mut self,
        step: &Step<'_>,
        mut st: State,
        target: u64,
        computed: bool,
        out: &mut Vec<State>,
    ) {
        let Step { loc, pre, flow } = *step;
        if target & HALF != 0 && target & !(HALF | 0xFF_FFFF) == 0 {
            st.pc = target;
            out.push(st);
            return;
        }
        let t = (target & 0xFF_FFFF) as u32;
        match flow {
            Flow::Call { ret } => {
                if Image::in_bios(u64::from(t)) {
                    self.report.bios_exits.insert(physical(u64::from(t)));
                    self.bios_return(loc, pre, &st, ret, out);
                    return;
                }
                let ret = (ret & 0xFF_FFFF) as u32;
                match st.frames.iter().position(|f| f.ret == ret) {
                    Some(i) => {
                        st.frames.truncate(i + 1);
                        st.frames[i].sp = None;
                    }
                    None => st.frames.push(Frame { ret, sp: st.sp() }),
                }
                self.report.entries.insert(t);
            }
            Flow::Return => {
                if let Some(i) = st.frames.iter().rposition(|f| f.ret == t) {
                    st.frames.truncate(i);
                }
            }
            Flow::Jump | Flow::Trap(_) => {
                if Image::in_bios(u64::from(t)) {
                    self.report.bios_calls.insert(loc.addr);
                }
                if computed || logical(u64::from(t)).1 != logical(u64::from(loc.addr)).1 {
                    self.report.entries.insert(t);
                }
            }
        }
        st.pc = u64::from(t);
        out.push(st);
    }

    fn run_trail(&self, t: &Trail, mut st: State) -> Option<Done> {
        let n = t.blocks.len();
        for b in &t.blocks[..n - 1] {
            let d = eval::run(&self.img, &self.facts, &self.opts.map, b, &st);
            let Exit::To(next) = d.exit else {
                return None;
            };
            st = d.state;
            st.pc = next;
        }
        Some(eval::run(
            &self.img,
            &self.facts,
            &self.opts.map,
            &t.blocks[n - 1],
            &st,
        ))
    }

    fn bounds(&self, t: &Trail, sides: &[u64]) -> Option<BTreeMap<u64, State>> {
        let first = t.blocks.first()?;
        let mut consts: Vec<u64> = t.blocks.iter().flat_map(|b| eval::constants(b)).collect();
        consts.sort_unstable();
        consts.dedup();
        for (leaf, width) in eval::leaves(first) {
            if t.pre.reg(leaf).masked(mask_of(width)).elems().is_some() {
                continue;
            }
            let m = mask_of(width);
            let mut points: Vec<u64> = vec![0, m];
            for c in &consts {
                let c = c & m;
                points.extend([c.wrapping_sub(1) & m, c, (c + 1) & m]);
            }
            points.sort_unstable();
            points.dedup();
            let side_of = |v: u64| -> Option<u64> {
                let mut s = t.pre.clone();
                s.regs[leaf.index()] = with_low(t.pre.reg(leaf), m, Abs::K(v));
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
                    let low = Abs::of(rs.iter().flat_map(|(a, b)| *a..=*b));
                    s.regs[leaf.index()] = with_low(t.pre.reg(leaf), m, low);
                }
                let d = self.run_trail(t, s)?;
                out.insert(side, d.state);
            }
            return Some(out);
        }
        None
    }
}

/// `low` in the bits of `m`, with the other bits of `reg` when they are
/// known; otherwise only `low`, since the compare and what follows read the
/// bits of `m`.
fn with_low(reg: &Abs, m: u64, low: Abs) -> Abs {
    let (hm, hb) = reg.known();
    if hm & !m == !m {
        low.map(|lv| (hb & !m) | lv)
    } else {
        low
    }
}

fn mask_of(w: relift_ir::Width) -> u64 {
    if w.bits() >= 64 {
        u64::MAX
    } else {
        (1u64 << w.bits()) - 1
    }
}

fn in_bios_bits(t: &Abs) -> bool {
    let (m, b) = t.known();
    m & 0xFF_F000 == 0xFF_F000 && b & 0xFF_F000 == 0
}

fn unknown_bank(t: &Abs) -> bool {
    let (m, _) = t.known();
    m & 0x7FFF == 0x7FFF && m & 0x7F_8000 != 0x7F_8000
}
