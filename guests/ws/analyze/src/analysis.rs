//! The discovery driver: paths of states from the roots, merged per block
//! address, bank and call stack, widened when they grow, and run again
//! when a byte of internal RAM they read gains a stored value.

use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_cpu_x86_v30mz::{ENTRY, HALF, Options, SyncPolicy, lift_bytes, regs};
use relift_ir::{Block, Flow, IoMap};

use crate::eval::{self, Done, Exit, FRAMES_MAX, Facts, Frame, Key, State};
use crate::image::{
    BANK_PORTS, BANK_RESET, Byte, IVT_END, Image, PORT_INT_BASE, RESET, Window, linear, window,
};
use crate::report::{CodeSrc, Loc, Report, UnresolvedKind};
use crate::val::{Abs, SET_MAX};

const KEY_STATES: usize = 12;
const RUN_VISITS: u32 = 256;
const RUN_STEPS: u32 = 1 << 20;
const TRAIL_MAX: usize = 8;
const GROWTH_MAX: u16 = 24;
const FETCH: usize = 16;

/// What discovery may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Instructions evaluated at most.
    pub budget: u64,
}

impl Default for Config {
    fn default() -> Config {
        Config { budget: 5_000_000 }
    }
}

/// The address map of the console: internal RAM and SRAM are memory, the
/// ROM windows read as memory and ignore writes, and the ports above the 1
/// MiB of memory are devices.
#[must_use]
pub fn io_map() -> IoMap {
    use relift_ir::{AddrClass, IoRange};
    IoMap {
        ranges: vec![
            IoRange {
                first: 0x2_0000,
                last: 0xF_FFFF,
                read: AddrClass::Memory,
                write: AddrClass::Device,
            },
            IoRange {
                first: u64::from(relift_cpu_x86_v30mz::PORTS),
                last: u64::from(relift_cpu_x86_v30mz::PORTS) + 0xFF,
                read: AddrClass::Device,
                write: AddrClass::Device,
            },
        ],
        default: AddrClass::Memory,
    }
}

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::Every,
    }
}

/// Discovers the code of the cartridge image `rom` from the reset entry
/// FFFF:0000 with every bank register at its power-on value.
///
/// # Errors
///
/// The image has no valid footer.
pub fn analyze(rom: &[u8], config: Config) -> relift_ws_formats::Result<Report> {
    analyze_from(rom, &[RESET], config)
}

/// [`analyze`] from the block addresses `roots` (`CS << 16 | IP`); the
/// first runs with the power-on state, the others as interrupt handlers
/// with the bank registers at their power-on values.
///
/// # Errors
///
/// The image has no valid footer.
pub fn analyze_from(
    rom: &[u8],
    roots: &[u32],
    config: Config,
) -> relift_ws_formats::Result<Report> {
    let mut d = Driver::new(Image::new(rom)?, config);
    let boot: [Abs; 4] = std::array::from_fn(|_| Abs::K(u64::from(BANK_RESET)));
    for (i, r) in roots.iter().enumerate() {
        if i == 0 {
            let mut s = State::unknown(u64::from(*r));
            s.ports = boot.clone();
            s.regs[regs::IE.index()] = Abs::K(0);
            s.regs[regs::REP.index()] = Abs::K(0);
            d.report.entries.insert(*r);
            d.insert(s);
        } else {
            d.root(*r, &boot);
        }
    }
    d.drain();
    d.report.stats.keys = d.keys.len();
    let entries = d.report.entries.clone();
    d.report.functions = d
        .report
        .instructions
        .keys()
        .filter(|l| entries.contains(&l.pc))
        .cloned()
        .collect();
    Ok(d.report)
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
    roots: HashSet<(u32, Vec<Abs>)>,
    report: Report,
}

fn at_ip(pc: u64, i: u32) -> u32 {
    let cs = ((pc >> 16) & 0xFFFF) as u32;
    let ip = ((pc as u32).wrapping_add(i)) & 0xFFFF;
    linear(u64::from(cs << 16 | ip))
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

    fn root(&mut self, at: u32, ports: &[Abs; 4]) {
        if !self.roots.insert((at, ports.to_vec())) {
            return;
        }
        self.report.entries.insert(at);
        let mut s = State::unknown(u64::from(at));
        s.ports = ports.clone();
        s.regs[regs::REP.index()] = Abs::K(0);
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

    fn fetch(&self, st: &State) -> Result<(CodeSrc, Vec<u8>), UnresolvedKind> {
        let pc = st.pc & 0xFFFF_FFFF;
        let banks = st.banks();
        let a = linear(pc);
        match self.img.locate(a, &banks) {
            Byte::Rom(offset) => Ok((
                CodeSrc::Rom { offset },
                (0..FETCH as u32)
                    .map(|i| self.img.fixed(at_ip(pc, i), &banks).unwrap_or(0xFF))
                    .collect(),
            )),
            Byte::Iram => {
                let mut bytes = Vec::new();
                let mut scratch = Vec::new();
                for i in 0..FETCH as u32 {
                    match eval::read_byte(&self.img, &self.facts, st, at_ip(pc, i), &mut scratch) {
                        Abs::K(v) => bytes.push(v as u8),
                        _ => break,
                    }
                }
                if bytes.is_empty() {
                    Err(UnresolvedKind::IramUnknown)
                } else {
                    Ok((CodeSrc::Iram { bytes: Vec::new() }, bytes))
                }
            }
            Byte::RomUnknown => Err(UnresolvedKind::Bank),
            Byte::Open | Byte::Device => Err(UnresolvedKind::Unmapped),
        }
    }

    fn lift(&mut self, bytes: &[u8], pc: u64) -> Lifted {
        let mut w = [0u8; FETCH];
        w[..bytes.len().min(FETCH)].copy_from_slice(&bytes[..bytes.len().min(FETCH)]);
        if let Some(l) = self.lifted.get(&(pc, w)) {
            return l.clone();
        }
        let l = lift_bytes(&w, pc, &self.opts)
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
        for (p, v) in &d.ports {
            let Some(vals) = v.elems() else {
                continue;
            };
            if *p == PORT_INT_BASE {
                self.report
                    .vector_base
                    .extend(vals.iter().map(|x| *x as u8));
            } else if BANK_PORTS.contains(p) {
                self.report
                    .bank_writes
                    .entry(*p)
                    .or_default()
                    .extend(vals.iter().map(|x| *x as u8));
            }
        }
        for (slot, v) in &d.vectors {
            debug_assert!(*slot < IVT_END);
            for t in v.elems().unwrap_or_default() {
                let t = t as u32;
                self.report.vectors.entry(*slot).or_default().insert(t);
                let ports = d.state.ports.clone();
                self.root(t, &ports);
            }
        }
    }

    fn return_to_caller(st: &State, out: &mut Vec<State>) {
        let mut s = st.clone();
        let Some(f) = s.frames.pop() else {
            return;
        };
        for r in regs::R16.iter().chain(&[regs::ES, regs::DS]) {
            s.regs[r.index()] = Abs::T;
        }
        for r in &mut s.regs[regs::CY.index()..=regs::V.index()] {
            *r = Abs::T;
        }
        s.regs[regs::SP.index()] = f.sp.map_or(Abs::T, |v| Abs::K(u64::from(v)));
        s.regs[regs::CS.index()] = Abs::K(u64::from(f.ret >> 16));
        s.pc = u64::from(f.ret);
        out.push(s);
    }

    fn split_bank(&mut self, s: &State) -> bool {
        let Some(i) = s.window_port() else {
            return false;
        };
        let Some(vals) = s.ports[i].elems().filter(|v| v.len() > 1) else {
            return false;
        };
        for v in vals {
            let mut n = s.clone();
            n.ports[i] = Abs::K(v);
            self.insert(n);
        }
        true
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
            let addr = (pc & 0xFFFF_FFFF) as u32;
            let entry = pc >> 32 == ENTRY >> 32;
            if !entry {
                s.regs[regs::CS.index()] = Abs::K((pc >> 16) & 0xFFFF);
            }
            if !entry && self.split_bank(&s) {
                return;
            }
            let (src, bytes) = if entry {
                (CodeSrc::None, vec![0u8; FETCH])
            } else {
                match self.fetch(&s) {
                    Ok(x) => x,
                    Err(kind) => {
                        self.unresolved(
                            Loc {
                                pc: addr,
                                src: CodeSrc::None,
                            },
                            kind,
                        );
                        let mut out = Vec::new();
                        Self::return_to_caller(&s, &mut out);
                        for x in out {
                            self.insert(x);
                        }
                        return;
                    }
                }
            };
            let Some((block, len)) = self.lift(&bytes, pc) else {
                let src = match src {
                    CodeSrc::Iram { .. } => CodeSrc::Iram {
                        bytes: bytes.clone(),
                    },
                    o => o,
                };
                self.unresolved(Loc { pc: addr, src }, UnresolvedKind::Lift);
                return;
            };
            let loc = Loc {
                pc: addr,
                src: match src {
                    CodeSrc::Iram { .. } => CodeSrc::Iram {
                        bytes: bytes[..usize::from(len).min(bytes.len())].to_vec(),
                    },
                    o => o,
                },
            };
            if pc >> 32 == 0 {
                self.report.instructions.insert(loc.clone(), len);
            }
            let pre = s.clone();
            let d = eval::run(&self.img, &self.facts, &block, &s);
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
            let sp_before = s.sp();
            let next = self.successors(&loc, entry, sp_before, d, trail.as_ref());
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
                    .entry((x.pc & 0xFFFF_FFFF) as u32)
                    .or_insert(addr);
                s = x;
                continue;
            }
            for x in next {
                self.report
                    .preds
                    .entry((x.pc & 0xFFFF_FFFF) as u32)
                    .or_insert(addr);
                self.insert(x);
            }
            return;
        }
    }

    fn successors(
        &mut self,
        loc: &Loc,
        entry: bool,
        sp_before: Option<u32>,
        d: Done,
        trail: Option<&Trail>,
    ) -> Vec<State> {
        let mut out = Vec::new();
        let flow = d.flow;
        let st = d.state;
        match d.exit {
            Exit::To(t) => self.go(st, t, flow, sp_before, false, &mut out),
            Exit::Select { taken, not_taken } => {
                match trail.and_then(|t| self.bounds(t, &[taken, not_taken])) {
                    Some(sides) => {
                        self.report.stats.bounded += 1;
                        for (t, s) in sides {
                            self.go(s, t, flow, sp_before, false, &mut out);
                        }
                    }
                    None => {
                        for t in [taken, not_taken] {
                            self.go(st.clone(), t, flow, sp_before, false, &mut out);
                        }
                    }
                }
            }
            Exit::Dyn(Abs::S(ts)) => {
                for t in ts.iter() {
                    self.go(st.clone(), *t, flow, sp_before, true, &mut out);
                }
            }
            Exit::Dyn(t) => match flow {
                Flow::Return => {
                    let (m, b) = t.known();
                    let fits = |r: u32| (u64::from(r) ^ b) & m & 0xFFFF_FFFF == 0;
                    match st.frames.last().copied() {
                        Some(f) if fits(f.ret) => {
                            let mut s = st;
                            s.frames.pop();
                            s.regs[regs::CS.index()] = Abs::K(u64::from(f.ret >> 16));
                            s.pc = u64::from(f.ret);
                            out.push(s);
                        }
                        Some(_) => self.unresolved(loc.clone(), UnresolvedKind::Return),
                        None if st.cut => self.unresolved(loc.clone(), UnresolvedKind::Return),
                        None => {}
                    }
                }
                Flow::Call { ret } => {
                    self.unresolved(loc.clone(), UnresolvedKind::Call);
                    let mut s = st;
                    s.frames.push(Frame {
                        ret: ret as u32,
                        sp: sp_before,
                    });
                    Self::return_to_caller(&s, &mut out);
                }
                _ => {
                    let kind = if entry {
                        UnresolvedKind::Vector
                    } else {
                        UnresolvedKind::Jump
                    };
                    self.unresolved(loc.clone(), kind);
                    Self::return_to_caller(&st, &mut out);
                }
            },
        }
        out
    }

    fn go(
        &mut self,
        mut st: State,
        target: u64,
        flow: Flow,
        sp_before: Option<u32>,
        computed: bool,
        out: &mut Vec<State>,
    ) {
        let synthetic = target >> 32 != 0;
        let t = (target & 0xFFFF_FFFF) as u32;
        match flow {
            Flow::Call { ret } => {
                let ret = ret as u32;
                match st.frames.iter().position(|f| f.ret == ret) {
                    Some(i) => {
                        st.frames.truncate(i + 1);
                        st.frames[i].sp = None;
                    }
                    None => st.frames.push(Frame { ret, sp: sp_before }),
                }
                if !synthetic {
                    self.report.entries.insert(t);
                }
            }
            Flow::Return => {
                if let Some(i) = st.frames.iter().rposition(|f| f.ret == t) {
                    st.frames.truncate(i);
                }
            }
            Flow::Jump | Flow::Trap(_) => {
                let far = st.pc >> 32 == 0 && (st.pc >> 16) as u32 != t >> 16;
                if (computed || far) && !synthetic {
                    self.report.entries.insert(t);
                }
            }
        }
        st.pc = target;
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
                    let low = Abs::of(rs.iter().flat_map(|(a, b)| *a..=*b));
                    let (hm, hb) = t.pre.reg(leaf).known();
                    s.regs[leaf.index()] = if hm & !m == !m {
                        low.map(|lv| (hb & !m) | lv)
                    } else {
                        low
                    };
                }
                let d = self.run_trail(t, s)?;
                out.insert(side, d.state);
            }
            return Some(out);
        }
        None
    }
}

fn mask_of(w: relift_ir::Width) -> u64 {
    if w.bits() >= 64 {
        u64::MAX
    } else {
        (1u64 << w.bits()) - 1
    }
}

/// Whether the block address `pc` lies in a ROM window.
#[must_use]
pub fn in_rom_window(pc: u32) -> bool {
    matches!(window(linear(u64::from(pc))), Window::Rom(_))
}
