//! The static walk: paths of abstract states from the roots through the
//! lifted blocks, until nothing new is found.

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_mos6502::{ENTRY, Options, SyncPolicy, lift_bytes, matched_bytes, regs};
use relift_ir::{Block, Flow};
use relift_ramcode::RamImage;

use crate::eval::{Cell, Cx, InitRam, State, step};
use crate::machine::{Machine, PageMap, SourceId, SourceKind};
use crate::report::{Loc, Miss, RamForm, Report};
use crate::val::V;

/// The S a root starts with: room above it for the pops of a routine that
/// drops its caller's return address.
pub const ROOT_S: u8 = 0xF0;

/// The source id of the interrupt entry blocks' locations.
pub const ENTRY_SRC: SourceId = SourceId(u16::MAX);

/// Where discovery starts besides the vectors.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Root<C> {
    /// An interrupt entry block (IRQ 0, NMI 1, RESET 2) in a control state.
    Entry {
        /// The entry.
        kind: u8,
        /// The control state.
        ctl: C,
    },
    /// An address entered with registers not known.
    At {
        /// The address.
        addr: u16,
        /// The control state.
        ctl: C,
    },
}

/// Bytes of a source that exist before RESET (a bank the machine fills
/// before the CPU runs, in any source, not only main RAM).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Load {
    /// The source.
    pub src: SourceId,
    /// The offset of the first byte.
    pub off: u32,
    /// The bytes.
    pub bytes: Vec<u8>,
}

/// What the build-time concrete run found, as discovery takes it.
#[derive(Clone, Debug)]
pub struct Seed<C> {
    /// The computed transfers it took, with the control state then.
    pub targets: BTreeSet<(u16, C)>,
    /// Each RAM version's first instruction it ran: address, control state,
    /// the RAM as it was then (an index into `snapshots`) and S then (the
    /// snapshot's stack holds the return addresses of the calls it is in).
    pub ram_roots: BTreeSet<(u16, C, usize, u8)>,
    /// RAM snapshots, one per RAM code version first entered.
    pub snapshots: Vec<InitRam>,
    /// The last byte stored at each CPU address (RAM vectors the run set).
    pub last: BTreeMap<u16, u8>,
}

impl<C> Default for Seed<C> {
    fn default() -> Seed<C> {
        Seed {
            targets: BTreeSet::new(),
            ram_roots: BTreeSet::new(),
            snapshots: Vec::new(),
            last: BTreeMap::new(),
        }
    }
}

/// Discovery limits.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Distinct states kept at one address before they are joined.
    pub states: usize,
    /// Blocks run before discovery gives up.
    pub steps: usize,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            states: 8,
            steps: usize::MAX,
        }
    }
}

/// What discovery takes.
pub struct Input<'a, M: Machine> {
    /// The machine.
    pub machine: &'a M,
    /// The roots besides RESET in each power-on state.
    pub roots: Vec<Root<M::Ctl>>,
    /// Sources that hold bytes before RESET.
    pub loads: Vec<Load>,
    /// Candidate RAM contents (files a lifted BIOS loads): a target with no
    /// code in the RAM a path knows is tried in each image, as in each RAM
    /// snapshot of the build-time run.
    pub ram_images: Vec<RamImage>,
    /// Words the caller knows a RAM address holds.
    pub vectors: BTreeMap<u16, BTreeSet<u16>>,
    /// What the build-time concrete run found.
    pub seed: Option<Seed<M::Ctl>>,
}

/// The lift options discovery and the guest share for `m`.
#[must_use]
pub fn options<M: Machine>(m: &M) -> Options {
    Options {
        map: m.io_map(),
        sync: SyncPolicy::Every,
        variant: m.variant(),
    }
}

struct Seen<C> {
    states: Vec<State<C>>,
    joined: Option<State<C>>,
}

type Key = (u64, SourceId, u32, Option<u16>, usize);
type Pending<C> = (Loc, u16, usize, State<C>);

struct Walk<'a, M: Machine> {
    m: &'a M,
    inits: Vec<InitRam>,
    images: std::ops::Range<usize>,
    opts: Options,
    cfg: Config,
    seen: BTreeMap<Key, Seen<M::Ctl>>,
    work: VecDeque<(u64, usize, State<M::Ctl>)>,
    report: Report,
    stores: BTreeMap<Cell, BTreeSet<Option<u8>>>,
    pending: Vec<Pending<M::Ctl>>,
    ctls: BTreeSet<M::Ctl>,
    returns: BTreeMap<u16, (usize, M::Ctl)>,
    lost_return: bool,
    last: BTreeMap<u16, u8>,
}

impl<M: Machine> Walk<'_, M> {
    fn cx(&self, snap: usize) -> Cx<'_, M> {
        Cx {
            m: self.m,
            init: &self.inits[snap],
        }
    }

    fn join(&self, a: &State<M::Ctl>, b: &State<M::Ctl>) -> State<M::Ctl> {
        a.join(b, self.m.join_ctl(&a.ctl, &b.ctl))
    }

    fn push(&mut self, pc: u64, snap: usize, st: State<M::Ctl>) {
        let st = st.canonical();
        let (src, off) = if pc >= ENTRY {
            (ENTRY_SRC, (pc - ENTRY) as u32)
        } else {
            let a = (pc & 0xFFFF) as u16;
            match self.fetch_pages(&st.ctl, a).as_slice() {
                [p] => p.at(a),
                _ => (ENTRY_SRC, u32::MAX),
            }
        };
        let key = (pc, src, off, st.frames.last().copied(), snap);
        let limit = self.cfg.states;
        let joined = self.seen.get(&key).and_then(|s| s.joined.clone());
        if let Some(j) = joined {
            let n = self.join(&j, &st);
            if n == j {
                return;
            }
            if let Some(s) = self.seen.get_mut(&key) {
                s.joined = Some(n.clone());
            }
            self.work.push_back((pc, snap, n));
            return;
        }
        let seen = self.seen.entry(key).or_insert(Seen {
            states: Vec::new(),
            joined: None,
        });
        if seen.states.contains(&st) {
            return;
        }
        if seen.states.len() < limit {
            seen.states.push(st.clone());
            self.work.push_back((pc, snap, st));
            return;
        }
        let old = std::mem::take(&mut seen.states);
        let mut j = st;
        for s in &old {
            j = self.join(&j, s);
        }
        if let Some(s) = self.seen.get_mut(&key) {
            s.joined = Some(j.clone());
        }
        self.work.push_back((pc, snap, j));
    }

    /// The pages an opcode fetch at `a` can come from in `ctl`.
    fn fetch_pages(&self, ctl: &M::Ctl, a: u16) -> Vec<PageMap> {
        let page = (a >> 8) as u8;
        let c = self.m.page_candidates(ctl, page);
        if c.len() == 1 {
            vec![self.m.fetch_page(ctl, page)]
        } else {
            c
        }
    }

    fn byte_in(&self, st: &State<M::Ctl>, snap: usize, p: PageMap, a: u16) -> Option<u8> {
        let (src, off) = p.at(a);
        match self.m.source_kind(src) {
            SourceKind::Ram => st
                .cell((src, off), &self.inits[snap])
                .and_then(|v| v.k())
                .map(|v| v as u8),
            SourceKind::Rom => self.m.rom(src).and_then(|r| r.get(off as usize)).copied(),
            SourceKind::Io | SourceKind::Open => None,
        }
    }

    /// The instruction at `a` when the page there shows `p`: its location
    /// and bytes (later bytes from the page they fall in).
    fn fetch_in(
        &self,
        st: &State<M::Ctl>,
        snap: usize,
        p: PageMap,
        a: u16,
    ) -> Option<(Loc, [u8; 8], usize)> {
        let (src, off) = p.at(a);
        let first = self.byte_in(st, snap, p, a)?;
        let mut b = [first, 0, 0, 0, 0, 0, 0, 0];
        let mut known = 1;
        for (k, x) in b.iter_mut().enumerate().skip(1).take(2) {
            let n = a.wrapping_add(k as u16);
            let pages = if n >> 8 == a >> 8 {
                vec![p]
            } else {
                self.fetch_pages(&st.ctl, n)
            };
            let mut vals = pages.into_iter().map(|q| self.byte_in(st, snap, q, n));
            let Some(Some(first)) = vals.next() else {
                break;
            };
            if !vals.all(|v| v == Some(first)) {
                break;
            }
            *x = first;
            known += 1;
        }
        Some((Loc { addr: a, src, off }, b, known))
    }

    fn run(&mut self) {
        while let Some((pc, snap, st)) = self.work.pop_front() {
            if self.report.steps >= self.cfg.steps {
                self.report.truncated = true;
                return;
            }
            self.report.steps += 1;
            self.ctls.insert(st.ctl.clone());
            if pc >= ENTRY {
                let Ok(l) = lift_bytes(&[0; 8], pc, &self.opts) else {
                    continue;
                };
                let at = Loc {
                    addr: 0,
                    src: ENTRY_SRC,
                    off: (pc - ENTRY) as u32,
                };
                self.follow(at, snap, &l.block, &st, None);
                continue;
            }
            let a = (pc & 0xFFFF) as u16;
            let page = (a >> 8) as u8;
            let pages = self.fetch_pages(&st.ctl, a);
            let forks = pages.len() > 1;
            for p in pages {
                let mut st = st.clone();
                if forks {
                    st.ctl = self.m.assume(&st.ctl, page, p);
                }
                let (src, off) = p.at(a);
                let loc = Loc { addr: a, src, off };
                let Some((_, bytes, known)) = self.fetch_in(&st, snap, p, a) else {
                    if self.images.is_empty() || self.m.source_kind(src) != SourceKind::Ram {
                        self.report.miss(loc, Miss::NoCode(a));
                    }
                    continue;
                };
                let l = match lift_bytes(&bytes, pc, &self.opts) {
                    Ok(l) => l,
                    Err(_) => {
                        self.report.miss(loc, Miss::Unlifted);
                        continue;
                    }
                };
                if usize::from(l.len) > known {
                    self.report
                        .miss(loc, Miss::NoCode(a.wrapping_add(known as u16)));
                    continue;
                }
                if pc == u64::from(a) {
                    let len = l.len.max(1) as u8;
                    self.report.code.insert(loc, len);
                    if self.m.source_kind(loc.src) == SourceKind::Ram {
                        let raw = bytes[..usize::from(len)].to_vec();
                        let mask = matched_bytes(&bytes, a, &self.opts)
                            .unwrap_or_else(|_| vec![true; raw.len()]);
                        let key: Vec<u8> = raw
                            .iter()
                            .zip(&mask)
                            .map(|(b, m)| if *m { *b } else { 0 })
                            .collect();
                        self.report
                            .ram
                            .entry(loc)
                            .or_default()
                            .entry(key)
                            .or_insert(RamForm { raw, mask });
                    }
                }
                self.follow(loc, snap, &l.block, &st, Some(bytes));
            }
        }
    }

    fn follow(
        &mut self,
        at: Loc,
        snap: usize,
        block: &Block,
        st: &State<M::Ctl>,
        bytes: Option<[u8; 8]>,
    ) {
        let s = step(&self.cx(snap), block, st);
        if s.ctl_lost {
            let ctl = s.next.first().map(|(_, n)| n.ctl.clone());
            let open =
                ctl.is_some_and(|c| (0..=255u8).all(|p| self.m.page_candidates(&c, p).len() == 1));
            if open {
                self.report.miss(at, Miss::Banking);
            }
        }
        for (_, cell, v) in &s.stores {
            self.stores.entry(*cell).or_default().insert(*v);
        }
        if let Some((_, after)) = s.next.first() {
            let known = |a: u16| {
                after
                    .mem
                    .values()
                    .find(|(x, _)| *x == a)
                    .and_then(|(_, v)| v.k())
            };
            for (a, _, v) in &s.stores {
                let Some(v) = v else { continue };
                if let Some(lo) = known(a.wrapping_sub(1)) {
                    self.report
                        .vectors
                        .entry(a.wrapping_sub(1))
                        .or_default()
                        .insert(u16::from_le_bytes([lo as u8, *v]));
                }
                if let Some(hi) = known(a.wrapping_add(1)) {
                    self.report
                        .vectors
                        .entry(*a)
                        .or_default()
                        .insert(u16::from_le_bytes([*v, hi as u8]));
                }
            }
        }
        let flow = block.exit.flow;
        let s_before = st.regs[regs::S.index()].k();
        for (t, mut ns) in s.next {
            if let Flow::Call { ret } = flow {
                ns.frames.push(ret as u16);
                self.returns
                    .entry(ret as u16)
                    .or_insert((snap, ns.ctl.clone()));
            }
            match t {
                Some(t) => {
                    if matches!(flow, Flow::Return) && ns.frames.last() == Some(&(t as u16)) {
                        ns.frames.pop();
                    }
                    self.target(at, t, snap, ns);
                }
                None => self.unknown(at, snap, flow, bytes, s_before, ns),
            }
        }
    }

    fn unknown(
        &mut self,
        at: Loc,
        snap: usize,
        flow: Flow,
        bytes: Option<[u8; 8]>,
        s: Option<u32>,
        mut ns: State<M::Ctl>,
    ) {
        match (flow, bytes.map(|b| b[0])) {
            (Flow::Return, Some(0x40)) | (Flow::Return, None) => {}
            (Flow::Return, _) => {
                if let Some(r) = ns.frames.pop() {
                    self.target(at, u64::from(r), snap, ns);
                    return;
                }
                let pushed = s.is_some_and(|s| {
                    (1..=2u32).any(|k| {
                        let a = 0x100 | ((s + k) & 0xFF) as u16;
                        ns.mem
                            .values()
                            .any(|(x, v)| *x == a && matches!(v, V::M(..)))
                    })
                });
                if pushed {
                    self.report.miss(at, Miss::ComputedReturn);
                } else {
                    self.lost_return = true;
                }
            }
            (_, Some(0x6C)) => {
                let b = bytes.unwrap_or([0; 8]);
                let ptr = u16::from_le_bytes([b[1], b[2]]);
                self.pending.push((at, ptr, snap, ns));
            }
            (_, None) => {
                let v = self.m.vectors();
                let ptr = match at.off {
                    0 => v[2],
                    1 => v[0],
                    _ => v[1],
                };
                self.pending.push((at, ptr, snap, ns));
            }
            _ => self.report.miss(at, Miss::Computed),
        }
    }

    fn fetchable(&self, st: &State<M::Ctl>, snap: usize, a: u16) -> bool {
        self.fetch_pages(&st.ctl, a)
            .into_iter()
            .any(|p| self.fetch_in(st, snap, p, a).is_some())
    }

    fn target(&mut self, from: Loc, t: u64, snap: usize, st: State<M::Ctl>) {
        self.report.via.entry((t & 0xFFFF) as u16).or_insert(from);
        if t >= ENTRY {
            self.push(t, snap, st);
            return;
        }
        let a = (t & 0xFFFF) as u16;
        if self.fetchable(&st, snap, a) {
            self.push(t, snap, st);
            return;
        }
        let mut fresh = st.clone();
        fresh.mem.clear();
        fresh.lost = false;
        let images: Vec<usize> = self
            .images
            .clone()
            .filter(|i| self.fetchable(&fresh, *i, a))
            .collect();
        if images.is_empty() {
            self.report.miss(from, Miss::NoCode(a));
            return;
        }
        for i in images {
            self.push(t, i, fresh.clone());
        }
    }

    /// The words the vector at `ptr` can hold on path `st`, each with the
    /// control state that reads it: a vector in a window whose bank is not
    /// known is read from each candidate, the path going on in that bank.
    fn vector_words(&self, ptr: u16, snap: usize, st: &State<M::Ctl>) -> Vec<(u16, M::Ctl)> {
        let hi_ptr = (ptr & 0xFF00) | (ptr.wrapping_add(1) & 0x00FF);
        let page = (ptr >> 8) as u8;
        let mut words: BTreeSet<(u16, M::Ctl)> = BTreeSet::new();
        let cands = self.m.page_candidates(&st.ctl, page);
        let forks = cands.len() > 1;
        for p in cands {
            let ctl = if forks {
                self.m.assume(&st.ctl, page, p)
            } else {
                st.ctl.clone()
            };
            let rd = |a: u16| {
                let (src, off) = p.at(a);
                match self.m.source_kind(src) {
                    SourceKind::Rom => self.m.rom(src).and_then(|r| r.get(off as usize)).copied(),
                    SourceKind::Ram => st
                        .cell((src, off), &self.inits[snap])
                        .and_then(|v| v.k())
                        .map(|v| v as u8),
                    _ => None,
                }
            };
            if let (Some(l), Some(h)) = (rd(ptr), rd(hi_ptr)) {
                words.insert((u16::from_le_bytes([l, h]), ctl.clone()));
            }
            let (src, off) = p.at(ptr);
            if self.m.source_kind(src) != SourceKind::Ram {
                continue;
            }
            if hi_ptr == ptr.wrapping_add(1) {
                for w in self.report.vectors.get(&ptr).into_iter().flatten() {
                    words.insert((*w, ctl.clone()));
                }
            }
            if let (Some(l), Some(h)) = (self.last.get(&ptr), self.last.get(&hi_ptr)) {
                words.insert((u16::from_le_bytes([*l, *h]), ctl.clone()));
            }
            let (s2, o2) = p.at(hi_ptr);
            let vals = |cell: Cell| -> Vec<u8> {
                self.stores
                    .get(&cell)
                    .map(|v| v.iter().flatten().copied().collect())
                    .unwrap_or_default()
            };
            let (los, his) = (vals((src, off)), vals((s2, o2)));
            for l in &los {
                for h in &his {
                    words.insert((u16::from_le_bytes([*l, *h]), ctl.clone()));
                }
            }
        }
        words.into_iter().collect()
    }

    fn resolve_pending(&mut self, last: bool) -> bool {
        let mut more = false;
        for (at, ptr, snap, st) in self.pending.clone() {
            if last {
                self.report.miss(at, Miss::RamVector(ptr));
            }
            for (w, ctl) in self.vector_words(ptr, snap, &st) {
                let mut s = st.clone();
                s.ctl = ctl;
                let before = self.work.len();
                self.target(at, u64::from(w), snap, s);
                more |= self.work.len() > before;
            }
        }
        more
    }
}

fn init_ram(loads: &[Load]) -> InitRam {
    let mut out = InitRam::new();
    for l in loads {
        for (i, b) in l.bytes.iter().enumerate() {
            out.insert((l.src, l.off + i as u32), *b);
        }
    }
    out
}

/// Discovers the code reachable from `input`: RESET in every power-on
/// state, the roots, every interrupt entry in every control state reached,
/// and the concrete run's seed.
#[must_use]
pub fn analyze<M: Machine>(input: &Input<'_, M>, cfg: Config) -> Report {
    let m = input.machine;
    let base = init_ram(&input.loads);
    let mut inits = vec![base.clone()];
    let seed = input.seed.clone().unwrap_or_default();
    for s in &seed.snapshots {
        let mut i = base.clone();
        i.extend(s.iter().map(|(k, v)| (*k, *v)));
        inits.push(i);
    }
    for img in &input.ram_images {
        let mut i = base.clone();
        for (k, b) in img.bytes.iter().enumerate() {
            i.insert((SourceId(img.src), img.off as u32 + k as u32), *b);
        }
        inits.push(i);
    }
    let images = 1..inits.len();
    let mut w = Walk {
        m,
        inits,
        images,
        opts: options(m),
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report {
            vectors: input.vectors.clone(),
            ..Report::default()
        },
        stores: BTreeMap::new(),
        pending: Vec::new(),
        ctls: BTreeSet::new(),
        returns: BTreeMap::new(),
        lost_return: false,
        last: seed.last.clone(),
    };
    for ctl in m.power_on() {
        w.push(ENTRY + 2, 0, State::root(ROOT_S, ctl));
    }
    for (t, ctl) in &seed.targets {
        w.push(u64::from(*t), 0, State::root(ROOT_S, ctl.clone()));
    }
    for (a, ctl, snap, sp) in &seed.ram_roots {
        w.push(u64::from(*a), snap + 1, State::root(*sp, ctl.clone()));
    }
    for r in &input.roots {
        match r {
            Root::Entry { kind, ctl } => {
                w.push(
                    ENTRY + u64::from(*kind),
                    0,
                    State::root(ROOT_S, ctl.clone()),
                );
            }
            Root::At { addr, ctl } => w.push(u64::from(*addr), 0, State::root(ROOT_S, ctl.clone())),
        }
    }
    let mut entered: BTreeSet<M::Ctl> = BTreeSet::new();
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = w.resolve_pending(false);
        if w.lost_return {
            for (r, (snap, ctl)) in w.returns.clone() {
                if !w.seen.keys().any(|k| k.0 == u64::from(r)) {
                    w.push(u64::from(r), snap, State::root(ROOT_S, ctl));
                    more = true;
                }
            }
        }
        for c in w.ctls.clone() {
            if entered.insert(c.clone()) {
                for k in [0u64, 1] {
                    w.push(ENTRY + k, 0, State::root(ROOT_S, c.clone()));
                }
                more = true;
            }
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    w.resolve_pending(true);
    let stores = std::mem::take(&mut w.stores);
    let forms: Vec<(Loc, Vec<RamForm>)> = w
        .report
        .ram
        .iter()
        .map(|(l, f)| (*l, f.values().cloned().collect()))
        .collect();
    for (loc, list) in forms {
        let changed = list.iter().any(|f| {
            f.mask.iter().enumerate().any(|(i, m)| {
                *m && stores
                    .get(&(loc.src, loc.off + i as u32))
                    .is_some_and(|vs| {
                        vs.iter()
                            .flatten()
                            .any(|v| !list.iter().any(|g| g.mask[i] && g.raw.get(i) == Some(v)))
                    })
            })
        });
        if changed {
            w.report.miss(loc, Miss::SelfModifying);
        }
    }
    w.report
}
