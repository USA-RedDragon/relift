//! The discovery driver: paths of states from the roots, merged per
//! address and call stack, widened when they grow, and run again when a
//! byte of work RAM they read gains a stored value.

use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_cpu_tlcs900h::{HALF, Options, SyncPolicy, lift_bytes, regs};
use relift_ir::{Block, Flow, IoMap};

use crate::eval::{self, Done, Exit, FRAMES_MAX, Facts, Frame, Key, ROOT_STACK, State};
use crate::image::{BOOT_SP, Byte, Image};
use crate::report::{CodeSrc, Loc, Report, UnresolvedKind};
use crate::val::{Abs, SET_MAX};

const KEY_STATES: usize = 12;
const RUN_VISITS: u32 = 256;
const RUN_STEPS: u32 = 1 << 20;
const TRAIL_MAX: usize = 8;
const GROWTH_MAX: u16 = 24;
const FETCH: usize = 12;

/// What discovery may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Instructions evaluated at most.
    pub budget: u64,
    /// An address whose states [`Report::watched`] records, for debugging.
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

/// The address map of the console: the I/O page and the video chip are
/// devices, the flash chips and the BIOS area read as memory and write to
/// their command logic, the rest is memory.
#[must_use]
pub fn io_map() -> IoMap {
    use relift_ir::{AddrClass, IoRange};
    let dev = |first: u64, last: u64, read: AddrClass| IoRange {
        first,
        last,
        read,
        write: AddrClass::Device,
    };
    IoMap {
        ranges: vec![
            dev(0x00, 0xFF, AddrClass::Device),
            dev(0x8000, 0xBFFF, AddrClass::Device),
            dev(0x20_0000, 0x3F_FFFF, AddrClass::Memory),
            dev(0x80_0000, 0x9F_FFFF, AddrClass::Memory),
            dev(0xFF_0000, 0xFF_FFFF, AddrClass::Memory),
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
        prefetch: false,
    }
}

/// Discovers the code of the cartridge image `rom` from its entry point.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    let entry = if rom.len() >= 0x20 {
        u32::from_le_bytes([rom[0x1C], rom[0x1D], rom[0x1E], 0]) & 0xFF_FFFF
    } else {
        0
    };
    analyze_from(rom, &[entry], config)
}

/// [`analyze`] from the cartridge entries `roots`; the first runs with the
/// state the BIOS leaves at boot, the others as interrupt handlers.
#[must_use]
pub fn analyze_from(rom: &[u8], roots: &[u32], config: Config) -> Report {
    let mut d = Driver::new(Image::new(rom), config);
    for (i, r) in roots.iter().enumerate() {
        if i == 0 {
            let mut s = State::unknown(u64::from(*r), BOOT_SP);
            s.regs[regs::RFP.index()] = Abs::K(0);
            s.regs[regs::IFF.index()] = Abs::K(7);
            s.regs[regs::INTNEST.index()] = Abs::K(0);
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
        if Image::in_bios(at) || !self.roots.insert(at) {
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

    fn fetch(&self, st: &State, pc: u32) -> Result<(CodeSrc, Vec<u8>), UnresolvedKind> {
        match self.img.locate(pc) {
            Byte::Rom(_) => Ok((
                CodeSrc::Rom,
                (0..FETCH as u32)
                    .map(|i| self.img.fixed(pc + i).unwrap_or(0xFF))
                    .collect(),
            )),
            Byte::Ram => {
                let mut bytes = Vec::new();
                let mut scratch = Vec::new();
                for i in 0..FETCH as u32 {
                    match eval::read_byte(&self.img, &self.facts, st, pc + i, &mut scratch) {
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
            Byte::Bios(_) | Byte::Device => Err(UnresolvedKind::Unmapped),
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
        for (slot, v) in &d.vectors {
            for t in v.elems().unwrap_or_default() {
                let t = t as u32;
                if Image::in_bios(t) {
                    continue;
                }
                self.report.vectors.entry(*slot).or_default().insert(t);
                self.root(t);
            }
        }
    }

    fn clobbered(st: &State, sp: Option<u32>, keep_index: bool) -> State {
        let mut s = st.clone();
        for r in regs::R32.iter().chain(&regs::BANKS) {
            let keep = keep_index && [regs::XIX, regs::XIY, regs::XIZ].contains(r);
            if !keep {
                s.regs[r.index()] = Abs::T;
            }
        }
        if keep_index {
            for r in &regs::BANKS[..12] {
                s.regs[r.index()] = st.regs[r.index()].clone();
            }
        }
        for r in &mut s.regs[regs::SF.index()..=regs::CA.index()] {
            *r = Abs::T;
        }
        s.regs[regs::XSP.index()] = sp.map_or(Abs::T, |v| Abs::K(u64::from(v)));
        s
    }

    fn return_to_caller(&mut self, st: &State, bios: bool, out: &mut Vec<State>) {
        let mut s = st.clone();
        let Some(f) = s.frames.pop() else {
            return;
        };
        let mut n = Self::clobbered(&s, f.sp.map(|v| v.wrapping_add(4)), bios);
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
            if Image::in_bios(addr) {
                self.report.bios_exits.insert(addr);
                let mut out = Vec::new();
                self.return_to_caller(&s, true, &mut out);
                for x in out {
                    self.insert(x);
                }
                return;
            }
            let (src, bytes) = match self.fetch(&s, addr) {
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
                let names = ["xwa", "xbc", "xde", "xhl", "xix", "xiy", "xiz", "xsp"];
                let mut line = format!(
                    "{pc:x} frames {:x?}",
                    s.frames.iter().map(|f| f.ret).collect::<Vec<_>>()
                );
                for (i, n) in names.iter().enumerate() {
                    line.push_str(&format!(" {n}={:x?}", s.regs[i]));
                }
                line.push_str(&format!(
                    " b3xwa={:x?} rfp={:?}",
                    s.regs[regs::B3XWA.index()],
                    s.regs[regs::RFP.index()]
                ));
                self.report.watched.push(line);
            }
            let pre = s.clone();
            let d = eval::run(&self.img, &self.facts, &self.opts.map, &block, &s);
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
            let next = self.successors(&loc, u64::from(len), d, trail.as_ref());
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

    fn successors(&mut self, loc: &Loc, len: u64, d: Done, trail: Option<&Trail>) -> Vec<State> {
        let mut out = Vec::new();
        let flow = d.flow;
        let st = d.state;
        match d.exit {
            Exit::To(t) => self.go(loc, st, t, flow, false, &mut out),
            Exit::Select { taken, not_taken } => {
                match trail.and_then(|t| self.bounds(t, &[taken, not_taken])) {
                    Some(sides) => {
                        self.report.stats.bounded += 1;
                        for (t, s) in sides {
                            self.go(loc, s, t, flow, false, &mut out);
                        }
                    }
                    None => {
                        for t in [taken, not_taken] {
                            self.go(loc, st.clone(), t, flow, false, &mut out);
                        }
                    }
                }
            }
            Exit::Dyn(Abs::S(ts)) => {
                for t in ts.iter() {
                    self.go(loc, st.clone(), *t, flow, true, &mut out);
                }
            }
            Exit::Dyn(t) if in_bios_bits(&t) => {
                self.report.stats.bios_unknown += 1;
                match flow {
                    Flow::Call { ret } => {
                        let mut s = Self::clobbered(&st, st.sp().map(|v| v.wrapping_add(4)), true);
                        s.pc = ret & 0xFF_FFFF;
                        out.push(s);
                    }
                    _ => self.return_to_caller(&st, true, &mut out),
                }
            }
            Exit::Dyn(t) => match flow {
                Flow::Return => {
                    let (m, b) = t.known();
                    let fits = |r: u32| (u64::from(r) ^ b) & m & 0xFF_FFFF == 0;
                    let clobbered = st.frames.last().is_some_and(|f| {
                        f.sp.is_some() && st.sp() == f.sp.map(|v| v.wrapping_add(4)) && m == 0
                    });
                    if clobbered || st.frames.last().is_some_and(|f| !fits(f.ret)) {
                        self.unresolved(loc.clone(), UnresolvedKind::Return);
                    } else if let Some(f) = st.frames.last().copied() {
                        let mut s = st;
                        s.frames.pop();
                        s.pc = u64::from(f.ret);
                        out.push(s);
                    } else if st.cut {
                        self.unresolved(loc.clone(), UnresolvedKind::Return);
                    }
                }
                Flow::Call { ret } => {
                    self.unresolved(loc.clone(), UnresolvedKind::Call);
                    let mut s = Self::clobbered(&st, st.sp().map(|v| v.wrapping_add(4)), false);
                    s.pc = ret & 0xFF_FFFF;
                    out.push(s);
                }
                _ => {
                    self.unresolved(loc.clone(), UnresolvedKind::Jump);
                    self.return_to_caller(&st, false, &mut out);
                }
            },
        }
        let _ = len;
        out
    }

    fn go(
        &mut self,
        _loc: &Loc,
        mut st: State,
        target: u64,
        flow: Flow,
        computed: bool,
        out: &mut Vec<State>,
    ) {
        if target & HALF != 0 && target & !(HALF | 0xFF_FFFF) == 0 {
            st.pc = target;
            out.push(st);
            return;
        }
        let t = (target & 0xFF_FFFF) as u32;
        match flow {
            Flow::Call { ret } => {
                let ret = (ret & 0xFF_FFFF) as u32;
                if Image::in_bios(t) {
                    self.report.bios_exits.insert(t);
                    let mut s = Self::clobbered(&st, st.sp().map(|v| v.wrapping_add(4)), true);
                    s.pc = u64::from(ret);
                    out.push(s);
                    return;
                }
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
                if computed {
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
            let m = if width.bits() >= 64 {
                u64::MAX
            } else {
                (1u64 << width.bits()) - 1
            };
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

fn in_bios_bits(t: &Abs) -> bool {
    let (m, b) = t.known();
    m & 0xFF_0000 == 0xFF_0000 && b & 0xFF_0000 == 0xFF_0000
}
