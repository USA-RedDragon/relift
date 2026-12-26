use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_cpu_z80::{Entry, HALF, Options, SyncPolicy, Variant, lift_bytes, regs};
use relift_ir::{Block, Flow, IoMap, dce, simplify};
use relift_sms_formats::MapperKind;

use crate::eval::{self, Done, Exit, Facts, Need, Src, force, read_cell};
use crate::image::{Byte, Image, Machine};
use crate::report::{CodeSrc, Loc, Report, UnresolvedKind};
use crate::state::{Frame, Key, State, TAG_LIFE};

/// What sits at 0x0000 to 0x7FFF besides the cartridge.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Console {
    /// The Master System, Game Gear or SG-1000: cartridge ROM in slots 0 to
    /// 2 and work RAM at 0xC000.
    Sega,
    /// The ColecoVision: the BIOS at 0x0000, 1 KiB of RAM at 0x6000, the
    /// cartridge at 0x8000 and 0xC000, and the frame interrupt on NMI only.
    Cv,
    /// The MSX1: the C-BIOS or another 32 KiB BIOS in slot 0, the cartridge
    /// in slot 1, RAM in slot 3, the frame interrupt on INT (IM 1).
    Msx1,
}
use crate::val::Abs;

const KEY_STATES: usize = 24;

const RUN_VISITS: u16 = 256;

/// [`RUN_VISITS`] on the MSX: the C-BIOS clears and copies RAM and VRAM in
/// loops that a path would otherwise walk 256 times per run, and the
/// widening at [`KEY_STATES`] ends such a loop either way.
const MSX_RUN_VISITS: u16 = 32;

const RUN_STEPS: u32 = 1 << 16;

const TRAIL_MAX: usize = 8;

const REPLAY_SET_MAX: usize = 64;

const SHADOW_MAX: usize = 16;

#[derive(Clone, Copy, Debug)]
pub struct Config {
    pub mapper: MapperKind,
    pub nmi: bool,
    pub budget: u64,
    pub console: Console,
}

impl Config {
    #[must_use]
    pub fn new(mapper: MapperKind, nmi: bool) -> Config {
        Config {
            mapper,
            nmi,
            budget: 200_000_000,
            console: Console::Sega,
        }
    }

    /// An MSX1 cartridge in slot 1 with `mapper`.
    #[must_use]
    pub fn msx1(mapper: MapperKind) -> Config {
        Config {
            nmi: false,
            console: Console::Msx1,
            ..Config::new(mapper, false)
        }
    }

    /// A ColecoVision cartridge with `mapper` (`None` or `MegaCart`).
    #[must_use]
    pub fn colecovision(mapper: MapperKind) -> Config {
        Config {
            nmi: true,
            console: Console::Cv,
            ..Config::new(mapper, true)
        }
    }
}

#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    analyze_with_bios(rom, &[], config)
}

/// [`analyze`] with the BIOS image a ColecoVision maps at 0x0000; the
/// discovery starts at its reset vector.
#[must_use]
pub fn analyze_with_bios(rom: &[u8], bios: &[u8], config: Config) -> Report {
    let img: Box<dyn Machine + '_> = match config.console {
        Console::Cv => Box::new(Image::colecovision(rom, config.mapper, bios)),
        Console::Msx1 => Box::new(Image::msx1(rom, config.mapper, bios)),
        Console::Sega => Box::new(Image::new(rom, config.mapper)),
    };
    let mut d = Driver::with_image(img, config);
    match config.console {
        Console::Cv | Console::Msx1 => d.insert(d.reset()),
        Console::Sega => d.work.push_back(Work::Path(d.reset())),
    }
    d.run();
    d.report.stats.keys = d.keys.len();
    d.report
}

/// Discovery of the code of `machine` from reset, with the interrupt entries
/// of `config` (its `mapper` and `console` are not used).
#[must_use]
pub fn analyze_machine<'a>(machine: Box<dyn Machine + 'a>, config: Config) -> Report {
    let mut d = Driver::with_image(machine, config);
    d.work.push_back(Work::Path(d.reset()));
    d.run();
    d.report.stats.keys = d.keys.len();
    d.report
}

type Mapping = ([u32; 4], u32, u16);

const ENTRY_SPS: usize = 16;

type LiftedInsn = (Rc<Block>, u8);

/// The most values of a code byte in RAM a path forks over.
const FETCH_FORKS: usize = 4;

/// Why an instruction's bytes could not be read.
enum Fetch {
    /// Nothing known: an open transfer of this kind.
    Open(UnresolvedKind),
    /// The RAM cell holds one of these few values: go on with each.
    Fork(u16, Vec<u32>),
}

enum Work {
    Path(State),
    Root(Mapping, Entry),
}

#[derive(Default)]
struct Slot {
    states: Vec<State>,
    widened: Option<State>,
}

struct Trail {
    pre: State,
    leaf: Src,
    blocks: Vec<Rc<Block>>,
}

struct Driver<'a> {
    img: Box<dyn Machine + 'a>,
    config: Config,
    opts: Options,
    lifted: HashMap<(u64, [u8; 4]), Option<LiftedInsn>>,
    keys: HashMap<Key, Slot>,
    work: VecDeque<Work>,
    facts: Facts,
    readers: HashMap<u16, HashSet<Key>>,
    growth: HashMap<u16, u16>,
    irq_in: HashMap<Mapping, State>,
    nmi_in: HashMap<Mapping, State>,
    code_forks: HashSet<(u16, u32)>,
    report: Report,
}

impl<'a> Driver<'a> {
    #[cfg(test)]
    fn new(rom: &'a [u8], config: Config) -> Driver<'a> {
        Driver::with_image(Box::new(Image::new(rom, config.mapper)), config)
    }

    fn run_visits(&self) -> u16 {
        if self.img.is_msx() {
            MSX_RUN_VISITS
        } else {
            RUN_VISITS
        }
    }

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
            keys: HashMap::new(),
            work: VecDeque::new(),
            facts: Facts::default(),
            readers: HashMap::new(),
            growth: HashMap::new(),
            irq_in: HashMap::new(),
            nmi_in: HashMap::new(),
            code_forks: HashSet::new(),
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
            if self.report.stats.steps >= self.config.budget {
                self.report.stats.truncated = true;
                return;
            }
            self.report.stats.runs += 1;
            match w {
                Work::Path(s) => self.path(s),
                Work::Root(m, e) => self.root(m, e),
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

    fn fetch(&self, st: &State) -> Result<(Byte, Vec<u8>), Option<Fetch>> {
        let first = self.img.locate(st, st.pc);
        let mut bytes = Vec::with_capacity(4);
        for i in 0..4u16 {
            let at = st.pc.wrapping_add(i);
            let b = match self.img.locate(st, at) {
                Byte::Rom(off) => Some(self.img.rom_byte(off)),
                Byte::Cart(off) => Some(self.img.cart_byte(off)),
                Byte::Bios(off) => Some(self.img.bios_byte(off)),
                Byte::Value(v) => Some(v),
                Byte::Ram(c) => {
                    let mut scratch = Vec::new();
                    let v = read_cell(st, &self.facts, c, &mut scratch);
                    if i == 0 && v == Abs::B {
                        return Err(None);
                    }
                    if self.img.is_msx()
                        && i == 0
                        && v.k().is_none()
                        && let Some(e) = v.elems().filter(|e| e.len() <= FETCH_FORKS)
                    {
                        return Err(Some(Fetch::Fork(c, e)));
                    }
                    v.k().map(|v| v as u8)
                }
                Byte::Unknown => None,
            };
            match b {
                Some(b) => bytes.push(b),
                None => break,
            }
        }
        if bytes.is_empty() {
            return Err(Some(Fetch::Open(match first {
                Byte::Ram(_) => UnresolvedKind::RamUnknown,
                Byte::Unknown if st.pc >= 0x8000 && st.banks[2].k().is_some() => {
                    UnresolvedKind::CartRam
                }
                _ => UnresolvedKind::BankUnknown,
            })));
        }
        Ok((first, bytes))
    }

    fn lift(&mut self, bytes: &[u8], pc: u64) -> Option<LiftedInsn> {
        let mut w = [0u8; 4];
        w[..bytes.len()].copy_from_slice(bytes);
        let key = (pc | (bytes.len() as u64) << 40, w);
        if let Some(l) = self.lifted.get(&key) {
            return l.clone();
        }
        let l = lift_bytes(bytes, pc, &self.opts)
            .ok()
            .map(|l| (Rc::new(dce(&simplify(&l.block))), l.len as u8));
        self.lifted.insert(key, l.clone());
        l
    }

    fn unresolved(&mut self, loc: Loc, kind: UnresolvedKind) {
        self.report.unresolved.entry(loc).or_default().insert(kind);
    }

    fn assume_return(&mut self, st: &State) {
        let Some(f) = st.calls.last().copied() else {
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

    fn insert(&mut self, s: State) {
        let key = s.key();
        let slot = self.keys.entry(key).or_default();
        if let Some(w) = &slot.widened {
            let n = w.widen(&s);
            if &n != w {
                slot.widened = Some(n.clone());
                self.work.push_back(Work::Path(n));
            }
            return;
        }
        if slot.states.contains(&s) {
            return;
        }
        if slot.states.len() < KEY_STATES {
            slot.states.push(s.clone());
            self.work.push_back(Work::Path(s));
            return;
        }
        let w = slot.states.iter().fold(s, |acc, x| acc.widen(x));
        slot.states.clear();
        slot.widened = Some(w.clone());
        self.work.push_back(Work::Path(w));
    }

    fn requeue(&mut self, key: &Key) {
        if let Some(slot) = self.keys.get(key) {
            for s in slot.states.iter().chain(&slot.widened) {
                self.work.push_back(Work::Path(s.clone()));
            }
        }
    }

    fn record(&mut self, d: &Done, irq: bool, start: &Key) {
        let mut dirty = Vec::new();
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
            if grow(&mut self.facts.words, &mut self.growth, *c, v) {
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
        if st.interruptible() && self.config.console != Console::Cv {
            let ims: Vec<Entry> = match st.reg(regs::IM).elems() {
                Some(e) => e
                    .into_iter()
                    .filter_map(|i| Entry::maskable(i as u8))
                    .collect(),
                None => vec![Entry::Im0, Entry::Im1, Entry::Im2],
            };
            if Self::merge_in(&mut self.irq_in, m, st) {
                for e in ims {
                    self.work.push_back(Work::Root(m, e));
                }
            }
        }
        if self.config.nmi && Self::merge_in(&mut self.nmi_in, m, st) {
            self.work.push_back(Work::Root(m, Entry::Nmi));
        }
    }

    fn merge_in(map: &mut HashMap<Mapping, State>, m: Mapping, st: &State) -> bool {
        let shadow = [regs::AF_, regs::BC_, regs::DE_, regs::HL_, regs::IM];
        let n = match map.get(&m) {
            None if map.keys().filter(|k| k.0 == m.0 && k.1 == m.1).count() >= ENTRY_SPS => {
                return false;
            }
            None => {
                let mut r = st.clone();
                r.ram = st.ram.empty_like();
                r.calls.clear();
                r.tag = None;
                r.tag_age = 0;
                r.irq = true;
                r.pc = 0;
                r
            }
            Some(o) => {
                let same = o.regs.iter().zip(&st.regs).enumerate().all(|(i, (a, b))| {
                    if shadow.iter().any(|s| s.index() == i) {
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
                    *v = if shadow.iter().any(|s| s.index() == i) {
                        let j = o.regs[i].join(&st.regs[i]);
                        match &j {
                            Abs::S(e) if e.len() > SHADOW_MAX => Abs::T,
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
        let src = if e == Entry::Nmi {
            &self.nmi_in
        } else {
            &self.irq_in
        };
        let Some(mut st) = src.get(&m).cloned() else {
            return;
        };
        st.regs[regs::PC.index()] = Abs::T;
        let Some((block, _)) = self.lift(&[], e.addr()) else {
            return;
        };
        let start = st.key();
        match eval::run(&*self.img, &self.facts, &block, &st) {
            Ok(d) => {
                self.record(&d, true, &start);
                if let Exit::To(t) = d.exit {
                    let mut s = d.state;
                    s.pc = t as u16;
                    s.calls.clear();
                    s.irq_sp = s.sp();
                    if let Some(l) = self.loc_at(&s, s.pc) {
                        self.report.entries.insert(l);
                    }
                    self.insert(s);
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
            Need::Word(lo, ws) => {
                for w in ws {
                    let mut s = st.clone();
                    s.ram.insert(lo, Abs::K(w & 0xFF));
                    s.ram
                        .insert(st.ram_cell(lo.wrapping_add(1)), Abs::K(w >> 8));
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
            let (byte, bytes) = match self.fetch(&s) {
                Ok(x) => x,
                Err(None) => return,
                Err(Some(Fetch::Fork(c, elems))) => {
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
                Err(Some(Fetch::Open(kind))) => {
                    let loc = Loc {
                        addr: pc,
                        src: CodeSrc::Ram { bytes: Vec::new() },
                    };
                    self.unresolved(loc, kind);
                    self.assume_return(&s);
                    return;
                }
            };
            let Some((block, len)) = self.lift(&bytes, u64::from(pc)) else {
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
            self.report.instructions.insert(loc.clone(), len);
            if let Some(m) = Self::mapping(&s) {
                self.report.mappings.insert([m.0[0], m.0[1], m.0[2]]);
            }
            self.contribute(&s);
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
            if d.dead {
                self.record(&d, s.irq, &start_key);
                return;
            }
            self.record(&d, s.irq, &start_key);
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
            if next.len() == 1 && *count < self.run_visits() && n < RUN_STEPS {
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

    fn successors(&mut self, at: &At<'_>, d: Done, trail: Option<&Trail>) -> Vec<State> {
        let loc = at.loc;
        let mut out = Vec::new();
        let flow = d.flow;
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
                let shadow = st
                    .calls
                    .last()
                    .copied()
                    .filter(|f| ret && st.sp() == Some(f.sp.wrapping_add(2)));
                match shadow {
                    Some(f) => self.go(at, st, u64::from(f.ret), flow, true, &mut out),
                    None => {
                        let kind = match flow {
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
            let Some((half, _)) = self.lift(bytes, target) else {
                return;
            };
            let mut s = st.clone();
            s.pc = pc;
            let start = s.key();
            match eval::run(&*self.img, &self.facts, &half, &s) {
                Ok(d) => {
                    self.record(&d, s.irq, &start);
                    let f = d.flow;
                    match d.exit.clone() {
                        Exit::To(t) => self.go(at, d.state, t, f, false, out),
                        _ => {
                            let r = self.successors(at, d, None);
                            out.extend(r);
                        }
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

    #[test]
    fn a_store_fact_widens_after_sixteen_distinct_changes() {
        let mut driver = Driver::new(&[], Config::new(MapperKind::Sega, false));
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
