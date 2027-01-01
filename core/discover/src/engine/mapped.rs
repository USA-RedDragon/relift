//! Source-aware fetch and asynchronous memory effects for mapped code.
use super::*;
use relift_ir::{BinOp, Block, ExtKind};
use std::ops::RangeInclusive;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, PartialOrd, Ord)]
pub struct Mapping {
    pub bank: Option<u32>,
    pub masked: u32,
    pub handler: Option<usize>,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Site {
    pub source: u32,
    pub addr: u32,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Miss {
    Outside(u32),
    Invalid,
    Computed,
    Changed,
}
#[derive(Default, Debug, PartialEq, Eq)]
pub struct Report {
    pub code: BTreeMap<Site, Vec<u8>>,
    pub banks: BTreeSet<u32>,
    pub fanout: BTreeSet<u32>,
    pub returns: BTreeSet<Site>,
    pub misses: BTreeMap<Site, BTreeSet<Miss>>,
    pub switches: BTreeSet<Site>,
    pub guessed: BTreeMap<Site, BTreeSet<Miss>>,
    pub vectors: BTreeSet<u64>,
    pub unknown_vectors: BTreeSet<(Site, bool)>,
    /// Exact (vector, target) observations on unmasked, non-speculative
    /// foreground paths across rounds. Not roots or effect summaries.
    pub interrupt_samples: BTreeSet<(u64, u64)>,
    pub unmatched_returns: BTreeSet<Site>,
    pub entries: BTreeSet<Site>,
    pub tables: BTreeMap<Site, BTreeSet<u32>>,
    pub bounded: u64,
    pub keys: usize,
    pub steps: u64,
    pub truncated: bool,
}
/// Candidate targets of one mapped dispatch.
pub struct TableRoots {
    pub site: Site,
    pub bank: Option<u32>,
    pub targets: Vec<u32>,
}
pub struct Fetch {
    pub block: Block,
    pub bytes: Vec<u8>,
    pub interrupt_return: bool,
    pub resume: Option<u64>,
}
impl Fetch {
    /// Rebase a certified single-byte fallthrough inside a power-of-two page.
    /// The caller must check the encoding and the frontend's page contract.
    pub fn relocate(&mut self, pc: u64, page: u64) -> bool {
        let old = self.block.pc;
        if !page.is_power_of_two()
            || self.bytes.len() != 1
            || self.block.len != 1
            || self.block.bank.is_some()
            || self.interrupt_return
            || self.resume.is_some()
            || !matches!(self.block.exit.flow, Flow::Jump)
        {
            return false;
        }
        let mask = page - 1;
        if old & !mask != pc & !mask
            || old & mask == mask
            || pc & mask == mask
            || self.block.exit.next != Next::Const(old + 1)
        {
            return false;
        }
        self.block.pc = pc;
        self.block.exit.next = Next::Const(pc + 1);
        true
    }
}
/// A byte-addressed mapping. The source and full block PC identify a fetch.
/// The mask at a sync point has one bit per vector, set when disabled.
pub trait Map: Arch {
    fn source(&self, pc: u64, bank: Option<u32>) -> Option<u32>;
    fn window(&self, pc: u64) -> bool;
    fn banks(&self) -> u32;
    fn fetch(&self, pc: u64, bank: Option<u32>) -> Option<Fetch>;
    fn byte(&self, a: u32, bank: Option<u32>) -> Option<u8>;
    /// `range` covers every byte the store may touch, including the last.
    /// Only a single byte at an exact address can carry a known latch value.
    fn write(&self, m: &mut Mapping, range: RangeInclusive<u32>, v: Option<u32>);
    fn masked(&self, m: Mapping, regs: &[Val]) -> u32;
    /// If supplied, all stores of a synthetic interrupt entry are a hardware
    /// frame. Test each RAM byte against the interrupted stack pointer instead
    /// of the unknown pointer at the vector root.
    fn interrupt_frame(&self) -> Option<fn(Option<u32>, u32) -> bool> {
        None
    }
    /// Reset is optional for loader-only images.
    fn has_reset(&self) -> bool {
        true
    }
    /// Run handlers in each observed mapping instead of their join.
    fn separate_interrupt_banks(&self) -> bool {
        false
    }
    /// Track bounded handler writes and revisit only rounds where new effects
    /// could erase a live fact at an unmasked synchronization point.
    fn precise_interrupt_writes(&self) -> bool {
        false
    }
    /// A partial window can expose unmapped bytes or devices.
    fn executable(&self, _: u64, _: Option<u32>) -> bool {
        true
    }
    /// Does changing the selector leave the direct dispatch unit?
    fn leaves_source(&self, pc: u64, t: u64, before: Option<u32>, after: Option<u32>) -> bool {
        !self.redispatch() && self.window(pc) && before != after && self.window(t)
    }
    /// A possible fixed callback installed in RAM at this sync, read by
    /// the vector before any intervening writes. Adds evidence only: the
    /// original vector and all unresolved transfers are still walked.
    fn interrupt_candidate(&self, _: u64, _: &State) -> Option<u64> {
        None
    }
    /// Admit a candidate only when its entire body is a fixed interrupt leaf.
    fn interrupt_leaf(&self, _: u64) -> bool {
        false
    }
    /// Low and high byte locations of a late-bound memory vector.
    fn pointer(&self, _: &Fetch) -> Option<[u32; 2]> {
        None
    }
    /// Byte locations for stored vectors. Each must use its own address as
    /// the absolute state key, even for RAM beneath a read-only overlay.
    fn pointer_slot(&self, _: u32) -> bool {
        false
    }
    /// Resolve finite addresses and targets, recording call entries and tables.
    fn finite_transfers(&self) -> bool {
        false
    }
    /// Restrict register values on one arm of an unknown branch.
    fn refine(&self, _: &Fetch, _: bool, _: &mut [Val]) -> bool {
        false
    }
    /// Observe a discovered edge before merging its state at the destination.
    fn observe_edge(&self, _: Site, _: u64) {}
    /// Roots found by correlating vector installations and computed sites
    /// in the current code map. These roots never suppress a diagnostic.
    fn table_roots(&self, _: &Report) -> Vec<TableRoots> {
        Vec::new()
    }
    /// Pair unknown stack returns with calls to the same entry and mapping.
    fn scoped_returns(&self) -> bool {
        false
    }
    /// Saved continuations for link-register calls. Zero uses ambient returns.
    fn link_depth(&self) -> usize {
        0
    }
    /// Map vectors with the same interrupt mask to one effect group.
    fn interrupt_group(&self, index: usize) -> usize {
        index
    }
    /// Number of updates before widening a changing abstract value.
    fn widen_after(&self) -> u16 {
        MAX_VISITS
    }
    /// Initial register values outside reset (interrupt and fallback roots).
    fn asynchronous(&self) -> Vec<Val> {
        self.entry()
    }
    /// Partition incoming paths by an independent address latch before joining.
    fn address_latch(&self, _: &[Val]) -> Option<u32> {
        None
    }
    /// Observe peripheral stores alongside the committed selector registers.
    fn observes_stores(&self) -> bool {
        false
    }
    /// Return true for a selector write, even when the bank stays the same.
    fn select(
        &self,
        _: &mut Mapping,
        _: &Block,
        _: &mut [Val],
        _: &[(RangeInclusive<u32>, Option<u32>)],
    ) -> bool {
        false
    }
    /// Forget selector inputs an interrupt could have changed.
    fn forget_selector(&self, _: &mut [Val]) {}
    /// Whether a store range may write any mapping register.
    fn writes_bank(&self, range: &RangeInclusive<u32>) -> bool {
        self.bank_register().is_some_and(|p| range.contains(&p))
    }
    /// Memory-mapped bank selector, including writes made by handlers.
    fn bank_register(&self) -> Option<u32> {
        None
    }
    /// A selector write resumes through dispatch even inside the window.
    fn redispatch(&self) -> bool {
        false
    }
    /// High and low byte addresses of a programmable interrupt vector.
    /// All installations share the effect bit after the fixed vectors.
    fn vector_ports(&self) -> Option<[u32; 2]> {
        None
    }
    /// When enabled, lifts at a given PC depend only on the bytes read, not the bank.
    fn bank_independent_lift(&self) -> bool {
        false
    }
    /// Opt in only if a single-byte fallthrough depends on its location
    /// solely through the aligned page and the fallthrough PC. Zero disables reuse.
    fn linear_page(&self) -> u64 {
        0
    }
    /// Keep an unseen call continuation as a root even if the callee never returned.
    fn continuation_roots(&self) -> bool {
        false
    }
    /// Keep this many incoming states separate per mapped site and join further arrivals.
    fn distinct_states(&self) -> u32 {
        0
    }
    /// Include already visited states in the first overflow join.
    fn join_history(&self) -> bool {
        false
    }
    /// Select the initial mapping for each loader or hardware root.
    fn root_mapping(&self, _: u64, reset: Mapping) -> Mapping {
        reset
    }
    /// Additional roots with a known initial mapping.
    fn reset_roots(&self) -> &[u64] {
        &[]
    }
}
#[derive(Default, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct Path {
    m: Mapping,
    vector: [Option<u8>; 2],
    address: Option<u32>,
    links: usize,
    guessed: bool,
}
impl Report {
    fn miss(&mut self, site: Site, miss: Miss, guessed: bool) {
        let errors = if guessed {
            &mut self.guessed
        } else {
            &mut self.misses
        };
        errors.entry(site).or_default().insert(miss);
    }
}
#[derive(Default, Clone, PartialEq, Eq)]
struct Effect {
    frame: bool,
    bank: bool,
    all: bool,
    written: BTreeSet<u32>,
}
#[cfg(test)]
thread_local! {
    pub(crate) static RANGE_QUERIES: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// Conservative hull of all store addresses in this block. An unknown
/// byte index added to a constant base cannot select an unrelated device.
/// A possible wrap falls back to the full width, never a clipped range.
fn store_range(block: &Block) -> RangeInclusive<u32> {
    #[cfg(test)]
    RANGE_QUERIES.set(RANGE_QUERIES.get() + 1);
    let mut spans: Vec<(u128, u128)> = Vec::with_capacity(block.insts.len());
    let mut lo = u128::MAX;
    let mut hi = 0;
    for i in &block.insts {
        let mask = i.width.map_or(u128::MAX, |w| w.mask());
        let any = (0, mask);
        let span = match i.op {
            Op::Const(k) => (k.get() & mask, k.get() & mask),
            Op::Ext(ExtKind::Zero, x) => spans[x.index()],
            Op::Bin(BinOp::Add, x, y) => {
                let (a, b) = spans[x.index()];
                let (c, d) = spans[y.index()];
                if let Some(top) = b.checked_add(d).filter(|t| *t <= mask) {
                    (a + c, top)
                } else {
                    any
                }
            }
            Op::Concat(h, l) => {
                let w = block.width_of(l).unwrap().bits();
                let (a, b) = spans[h.index()];
                let (c, d) = spans[l.index()];
                ((a << w) | c, (b << w) | d)
            }
            Op::Store { addr, .. } | Op::IoStore { addr, .. } => {
                let (a, b) = spans[addr.index()];
                lo = lo.min(a);
                hi = hi.max(b);
                any
            }
            _ => any,
        };
        spans.push(span);
    }
    if lo > hi || hi > u128::from(u32::MAX) {
        0..=u32::MAX
    } else {
        lo as u32..=hi as u32
    }
}
struct Bus<'a, M> {
    map: &'a M,
    block: &'a Block,
    path: Path,
    switched: bool,
    installed: Vec<u64>,
    stores: Vec<(RangeInclusive<u32>, Option<u32>)>,
    unknown: bool,
    prior: &'a [Effect],
    next: &'a mut [Effect],
    exposed: &'a mut [BTreeSet<u32>],
}
impl<M: Map> Mem for Bus<'_, M> {
    fn load(&mut self, a: &Val, n: u8) -> Val {
        if self.map.finite_transfers() {
            if let Val::K(addr) = a {
                return self.map.rom(*addr, n).map_or(Val::Top, Val::K);
            }
            let Val::S(addrs) = a else { return Val::Top };
            let mut values = Vec::with_capacity(addrs.len());
            for &addr in addrs.iter() {
                let Some(value) = self.map.rom(addr, n) else {
                    return Val::Top;
                };
                values.push(value);
            }
            return Val::of(values);
        }
        if n == 1
            && let Val::K(a) = a
            && let Some(b) = self.map.byte(*a, self.path.m.bank)
        {
            return Val::K(u32::from(b));
        }
        Val::Top
    }
    fn store(&mut self, a: &Val, n: u8, v: &Val) {
        let k = |v: &Val| if let Val::K(x) = v { Some(*x) } else { None };
        let mask = self.block.addr_width.mask() as u32;
        let starts = match k(a) {
            Some(x) => x..=x,
            None => store_range(self.block),
        };
        let range = match starts.end().checked_add(u32::from(n) - 1) {
            Some(end) if end <= mask => *starts.start()..=end,
            _ => 0..=mask,
        };
        let value = if n == 1 && k(a).is_some() { k(v) } else { None };
        if self.map.writes_bank(&range) {
            self.switched |= self.map.redispatch();
            if let Some(i) = self.path.m.handler {
                self.next[i].bank = true;
            }
        }
        if let Some(ports) = self.map.vector_ports() {
            for (index, p) in ports.into_iter().enumerate() {
                if range.contains(&p) {
                    self.path.vector[index] = value.map(|x| x as u8);
                    self.unknown |= value.is_none();
                    if let [Some(hi), Some(lo)] = self.path.vector {
                        self.installed.push(u64::from(u16::from_be_bytes([hi, lo])));
                    }
                }
            }
        }
        if self.map.observes_stores() {
            self.stores.push((range.clone(), value));
        }
        self.map.write(&mut self.path.m, range.clone(), value);
        if let Some(i) = self.path.m.handler {
            if self.map.insn_addr(self.block.pc).is_none() && self.map.interrupt_frame().is_some() {
                self.next[i].frame = true;
                return;
            }
            let tracked = |a| {
                self.map
                    .ram(a)
                    .or_else(|| self.map.pointer_slot(a).then_some(a))
            };
            if let Some(a) = k(a) {
                self.next[i]
                    .written
                    .extend((0..u32::from(n)).filter_map(|x| tracked(a.wrapping_add(x) & mask)))
            } else if self.map.precise_interrupt_writes() && range.end() - range.start() <= 255 {
                self.next[i].written.extend(range.filter_map(tracked));
            } else {
                self.next[i].all = true
            }
        }
    }
}
impl<M: Map> Bus<'_, M> {
    fn sync(&mut self, st: &mut State) {
        let mask = self.map.masked(self.path.m, &st.regs);

        for (i, e) in self.prior.iter().enumerate() {
            if mask.checked_shr(i as u32).unwrap_or_default() & 1 != 0 {
                continue;
            }
            if e.bank {
                self.path.m.bank = None;
                self.path.m.masked = 0;
                self.map.forget_selector(&mut st.regs);
            }
            if e.all || e.frame || !e.written.is_empty() {
                let frame = self
                    .map
                    .interrupt_frame()
                    .filter(|_| e.frame)
                    .map(|writes| (writes, st.regs[usize::from(self.map.sp())].k()));
                st.mem.retain(|loc, _| {
                    !e.all
                        && !matches!(loc, Loc::Abs(a) if e.written.contains(a)
                        || frame.is_some_and(|(writes, sp)| writes(sp, *a)))
                });
                st.facts.mem.clear();
            }
            if self.map.precise_interrupt_writes() {
                self.exposed[i].extend(st.mem.keys().filter_map(|l| match l {
                    Loc::Abs(a) => Some(*a),
                    _ => None,
                }));
            }
        }
    }
}
/// A separate path is never updated in place. Keep its memory sorted
/// without retaining a whole tree of partially filled nodes per visit.
pub struct Snapshot {
    regs: Vec<Val>,
    mem: Vec<(Loc, Val)>,
}
impl agenda::PathState for State {
    type Snapshot = Snapshot;
    fn save(self) -> Snapshot {
        Snapshot {
            regs: self.regs,
            mem: self.mem.into_iter().collect(),
        }
    }
    fn load(saved: &Snapshot) -> State {
        saved.state()
    }
    fn matches(&self, saved: &Snapshot) -> bool {
        saved.matches(self)
    }
    fn include(&mut self, old: &Snapshot) {
        for (v, seen) in self.regs.iter_mut().zip(&old.regs) {
            if v != seen {
                *v = Val::Top;
            }
        }
        self.mem
            .retain(|k, v| old.mem.iter().any(|(a, b)| a == k && b == v));
    }
    fn merge(&mut self, ctx: State, widen: bool) -> bool {
        let mut changed = false;
        for (x, y) in self.regs.iter_mut().zip(&ctx.regs) {
            if x == y {
                continue;
            }
            let n = if widen { val::widen(x, y) } else { x.join(y) };
            if *x != n {
                *x = n;
                changed = true;
            }
        }
        let before = self.mem.len();
        self.mem.retain(|loc, v| ctx.mem.get(loc) == Some(v));
        changed || self.mem.len() != before
    }
}
impl Snapshot {
    fn matches(&self, st: &State) -> bool {
        self.regs == st.regs
            && self.mem.len() == st.mem.len()
            && self
                .mem
                .iter()
                .zip(&st.mem)
                .all(|((a, x), (b, y))| a == b && x == y)
    }
    fn state(&self) -> State {
        State {
            regs: self.regs.clone(),
            mem: self.mem.iter().cloned().collect(),
            facts: Facts::default(),
        }
    }
}
/// Intern the call suffix without copying it at each instruction.
#[derive(Default)]
struct Links {
    stacks: Vec<Rc<[u64]>>,
    ids: HashMap<Rc<[u64]>, usize>,
}
impl Links {
    fn get(&self, id: usize) -> &[u64] {
        if id == 0 { &[] } else { &self.stacks[id - 1] }
    }
    fn intern(&mut self, stack: &[u64]) -> usize {
        if stack.is_empty() {
            return 0;
        }
        if let Some(id) = self.ids.get(stack) {
            return *id;
        }
        let stack = Rc::<[u64]>::from(stack);
        self.stacks.push(stack.clone());
        self.ids.insert(stack, self.stacks.len());
        self.stacks.len()
    }
    fn push(&mut self, id: usize, ret: u64, depth: usize) -> usize {
        let stack = self.get(id);
        let mut next = stack[stack.len().saturating_sub(depth - 1)..].to_vec();
        next.push(ret);
        self.intern(&next)
    }
    fn pop(&mut self, id: usize) -> Option<(u64, usize)> {
        let stack = self.stacks.get(id.checked_sub(1)?)?.clone();
        let (ret, rest) = stack.split_last()?;
        Some((*ret, self.intern(rest)))
    }
}
type ReadSite = (Site, [u32; 2], Path, State, BTreeSet<u32>);
#[derive(Default)]
struct Pointers {
    /// A handler may see any installation, but both bytes must coexist.
    installs: BTreeSet<BTreeMap<u32, u8>>,
    unknown: BTreeSet<(u32, u32)>,
    reads: Vec<ReadSite>,
}
fn vector_bytes(map: &impl Map, st: &State) -> BTreeMap<u32, u8> {
    st.mem
        .iter()
        .filter_map(|(key, v)| match (key, v) {
            (Loc::Abs(a), Val::K(b)) if map.pointer_slot(*a) => Some((*a, *b as u8)),
            _ => None,
        })
        .collect()
}
impl Pointers {
    fn record(
        &mut self,
        map: &impl Map,
        range: &RangeInclusive<u32>,
        value: Option<u32>,
        st: &mut State,
    ) {
        let a = *range.start();
        if a == *range.end() && !map.pointer_slot(a) {
            return;
        }
        if let Some(v) = value {
            if map.ram(a).is_none() {
                st.mem.insert(Loc::Abs(a), Val::K(v));
            }
            self.installs.insert(vector_bytes(map, st));
        } else {
            self.unknown.insert((a, *range.end()));
            st.mem.retain(
                |k, _| !matches!(k, Loc::Abs(x) if range.contains(x) && map.pointer_slot(*x)),
            );
        }
    }
    fn resolve(&mut self, w: &mut Sources<'_, impl Map>) {
        for (site, slot, path, st, seen) in &mut self.reads {
            let direct = slot.map(|a| w.map.byte(a, path.m.bank));
            let local = vector_bytes(w.map, st);
            let mut follow = |[lo, hi]: [u8; 2]| {
                let target = u32::from(u16::from_le_bytes([lo, hi]));
                if seen.insert(target) {
                    w.report.tables.entry(*site).or_default().insert(target);
                    w.edge(*site, u64::from(target), *path, st.clone());
                }
            };
            if let [Some(lo), Some(hi)] = direct {
                follow([lo, hi]);
                continue;
            }
            if direct != [None, None] {
                continue;
            }
            if let [Some(lo), Some(hi)] = slot.map(|a| local.get(&a).copied()) {
                follow([lo, hi]);
                continue;
            }
            if path.m.handler.is_some() && slot.iter().all(|a| !local.contains_key(a)) {
                for installed in &self.installs {
                    if let [Some(lo), Some(hi)] = slot.map(|a| installed.get(&a).copied()) {
                        follow([lo, hi]);
                    }
                }
            }
        }
    }
    fn finish(&self, w: &mut Sources<'_, impl Map>, next: &mut [Effect]) {
        for (site, slot, path, _, seen) in &self.reads {
            let incomplete = seen.is_empty()
                || slot.iter().enumerate().any(|(i, a)| {
                    w.map.byte(*a, path.m.bank).is_none()
                        && (self.unknown.iter().any(|&(lo, hi)| (lo..=hi).contains(a))
                            || self
                                .installs
                                .iter()
                                .filter_map(|snapshot| snapshot.get(a))
                                .any(|v| !seen.iter().any(|t| t.to_le_bytes()[i] == *v)))
                });
            if incomplete {
                w.report.miss(*site, Miss::Computed, path.guessed);
                if let Some(i) = path.m.handler {
                    next[i].all = true;
                }
            }
        }
    }
}
type Continuation = (u64, u32, Option<u32>, Option<usize>);
struct Sources<'a, M> {
    map: &'a M,
    agenda: agenda::Agenda<(Fid, u64), State, Continuation>,
    contexts: Vec<(u32, Path)>,
    ids: BTreeMap<(u32, Path), usize>,
    report: Report,
    ambient: Option<Option<u32>>,
    modes: BTreeSet<u32>,
}
impl<M: Map> Sources<'_, M> {
    fn handler(&mut self, index: usize, pc: u64, bank: Option<u32>) {
        self.enqueue(
            pc,
            Path {
                m: Mapping {
                    bank,
                    handler: Some(self.map.interrupt_group(index)),
                    masked: 0,
                },
                ..Path::default()
            },
            self.empty(),
        );
    }
    fn note(&mut self, b: Option<u32>) {
        if self.map.separate_interrupt_banks() {
            self.modes.extend(b);
            return;
        }
        self.ambient = Some(match self.ambient {
            Some(old) if old != b => None,
            _ => b,
        })
    }
    fn empty(&self) -> State {
        State {
            regs: self.map.asynchronous(),
            mem: BTreeMap::new(),
            facts: Facts::default(),
        }
    }
    fn edge(&mut self, from: Site, pc: u64, path: Path, st: State) {
        self.map.observe_edge(from, pc);
        if let Some(a) = self.map.insn_addr(pc)
            && !self.map.code(a)
        {
            self.report.miss(from, Miss::Outside(a), path.guessed);
            return;
        }
        if self.map.window(pc) && path.m.bank.is_none() {
            let mut any = false;
            for b in 0..self.map.banks() {
                if !self.map.executable(pc, Some(b)) {
                    continue;
                }
                any = true;
                self.enqueue(
                    pc,
                    Path {
                        m: Mapping {
                            bank: Some(b),
                            ..path.m
                        },
                        guessed: path.guessed || self.map.redispatch(),
                        ..path
                    },
                    st.clone(),
                )
            }
            if any {
                self.report.fanout.insert(pc as u32);
            } else {
                self.report
                    .miss(from, Miss::Outside(pc as u32), path.guessed);
            }
        } else if !self.map.executable(pc, path.m.bank) {
            self.report
                .miss(from, Miss::Outside(pc as u32), path.guessed);
        } else {
            self.enqueue(pc, path, st)
        }
    }
    fn enqueue(&mut self, pc: u64, mut path: Path, st: State) {
        path.address = self.map.address_latch(&st.regs);
        let Some(src) = self.map.source(pc, path.m.bank) else {
            return;
        };
        let fid = *self.ids.entry((src, path)).or_insert_with(|| {
            self.contexts.push((src, path));
            self.contexts.len() - 1
        });
        self.agenda.push((fid, pc), st);
    }
}
/// Lifetime of immutable lifts keyed by source and full block address.
#[derive(Clone, Copy, Default)]
pub enum Lifts {
    /// Reuse the first fetch across visits and interrupt rounds.
    #[default]
    Retain,
    /// Release the lift after transfer, retaining only its encoding.
    Stream,
}

/// Run mapped transfers on the engine agenda. A changed interrupt write set
/// invalidates the previous round. Sync terminates an IR block, so masks
/// see the committed register writes of the instruction.
///
/// A return can implement a computed dispatch. When a round finds a target
/// outside the image or distinct from every call continuation, remember
/// that use across rounds. If the target becomes unknown, call pairing alone
/// no longer accounts for it. Classify only after all calls have been seen;
/// link IDs are local to a round, so compare destinations, not IDs.
pub fn discover<M: Map>(
    map: &M,
    reset: (u64, Mapping),
    vectors: &[u64],
    extra: &[u64],
    limits: Limits,
    lifts: Lifts,
) -> Report {
    let roots: Vec<_> = extra.iter().map(|&pc| (pc, None)).collect();
    discover_banked(map, reset, vectors, &roots, limits, lifts)
}

/// Like [`discover`], with an optional bank for each extra start. Only that
/// entry sees the selection. Its registers and memory remain unknown.
pub fn discover_banked<M: Map>(
    map: &M,
    reset: (u64, Mapping),
    vectors: &[u64],
    extra: &[(u64, Option<u32>)],
    limits: Limits,
    lifts: Lifts,
) -> Report {
    let mut cache = HashMap::new();
    let mut recent: Option<(u64, Fetch)> = None;
    let mut sampled = BTreeSet::new();
    let mut interrupt_samples = BTreeSet::new();
    let mut checked = BTreeSet::new();
    let mut effects =
        vec![Effect::default(); vectors.len() + usize::from(map.vector_ports().is_some())];
    let mut dispatches = BTreeSet::new();
    loop {
        let mut next = effects.clone();
        let mut exposed = vec![
            BTreeSet::new();
            if map.precise_interrupt_writes() {
                next.len()
            } else {
                0
            }
        ];
        let mut w = Sources {
            map,
            agenda: agenda::Agenda::new(
                map.distinct_states() as usize,
                map.join_history(),
                map.widen_after(),
                limits.steps,
            ),
            contexts: Vec::new(),
            ids: BTreeMap::new(),
            report: Report::default(),
            ambient: None,
            modes: BTreeSet::new(),
        };
        let root = |pc: u64| Site {
            addr: pc as u32,
            source: map.source(reset.0, reset.1.bank).unwrap_or_default(),
        };
        for &pc in std::iter::once(&reset.0)
            .filter(|_| map.has_reset())
            .chain(map.reset_roots())
        {
            w.enqueue(
                pc,
                Path {
                    m: map.root_mapping(pc, reset.1),
                    ..Path::default()
                },
                State {
                    regs: map.entry(),
                    mem: BTreeMap::new(),
                    facts: Facts::default(),
                },
            );
        }
        for &(pc, bank) in extra {
            let mut path = Path::default();
            path.m.bank = bank;
            w.edge(root(pc), pc, path, w.empty())
        }
        for &(i, target) in &sampled {
            w.handler(i, target, None);
        }
        let mut links = Links::default();
        let mut entries = BTreeMap::new();
        let mut known = BTreeMap::<_, Vec<(Site, Path, State)>>::new();
        let mut calls = BTreeSet::new();
        let mut queued = BTreeSet::new();
        let mut handler_code = BTreeSet::new();
        let mut resolved = BTreeSet::new();
        let mut banks = BTreeMap::<_, BTreeSet<_>>::new();
        let mut seen = BTreeSet::new();
        let mut irq = None;
        let mut entered = BTreeSet::new();
        let mut pointers = Pointers::default();
        let mut recovered = BTreeSet::new();
        loop {
            while let Some(((fid, pc), state)) = w.agenda.pop() {
                let (source, path) = w.contexts[fid];
                let m = path.m;
                w.note(m.bank);
                let addr = pc as u32 & val::mask(map.aw());
                let site = Site { source, addr };
                let current;
                let fetch = match lifts {
                    Lifts::Retain => cache
                        .entry((source, pc))
                        .or_insert_with(|| map.fetch(pc, m.bank))
                        .as_ref(),
                    Lifts::Stream if map.bank_independent_lift() && map.window(pc) => {
                        if !recent.as_mut().is_some_and(|(at, f)| {
                            if *at != pc {
                                if !f.relocate(pc, map.linear_page()) {
                                    return false;
                                }
                                *at = pc;
                            }
                            !f.bytes.is_empty()
                                && f.bytes.iter().enumerate().all(|(i, &x)| {
                                    map.byte(addr.wrapping_add(i as u32), m.bank) == Some(x)
                                })
                        }) {
                            recent = map.fetch(pc, m.bank).map(|f| (pc, f));
                        }
                        recent.as_ref().map(|(_, f)| f)
                    }
                    Lifts::Stream => {
                        current = map.fetch(pc, m.bank);
                        current.as_ref()
                    }
                };
                let Some(f) = fetch else {
                    w.report.miss(site, Miss::Invalid, path.guessed);
                    continue;
                };
                if map.insn_addr(pc).is_some() {
                    if let Some(i) = m.handler
                        && map.continuation_roots()
                    {
                        handler_code.insert((site, i));
                    }
                    w.report.code.entry(site).or_insert_with(|| f.bytes.clone());
                    if map.window(pc) {
                        w.report.banks.insert(source);
                    }
                }
                let mut bus = Bus {
                    map,
                    block: &f.block,
                    path,
                    switched: false,
                    installed: Vec::new(),
                    stores: Vec::new(),
                    unknown: false,
                    prior: &effects,
                    next: &mut next,
                    exposed: &mut exposed,
                };
                let mut done = eval::transfer::<false>(map, &f.block, state, &mut bus);
                for (range, value) in &bus.stores {
                    pointers.record(map, range, *value, &mut done.state);
                }
                if map.select(&mut bus.path.m, &f.block, &mut done.state.regs, &bus.stores) {
                    bus.switched = true;
                    if let Some(i) = m.handler {
                        bus.next[i].bank = true;
                    }
                }
                let instruction_bank = bus.path.m.bank;
                if f.block
                    .insts
                    .last()
                    .is_some_and(|i| matches!(i.op, Op::Sync))
                {
                    for (i, &vector) in vectors.iter().enumerate() {
                        if let Some(target) = map.interrupt_candidate(vector, &done.state)
                            && map
                                .masked(bus.path.m, &done.state.regs)
                                .checked_shr(i as u32)
                                .unwrap_or_default()
                                & 1
                                == 0
                        {
                            if !path.guessed && m.handler.is_none() {
                                interrupt_samples.insert((vector, target));
                            }
                            if checked.insert((i, target)) && map.interrupt_leaf(target) {
                                sampled.insert((i, target));
                                w.handler(i, target, None);
                            }
                        }
                    }
                    bus.sync(&mut done.state);
                }
                let mut after = bus.path;
                let out = after.m;
                if bus.switched && map.window(pc) {
                    w.report.switches.insert(site);
                }
                if bus.unknown {
                    w.report.unknown_vectors.insert((site, path.guessed));
                }
                for target in bus.installed {
                    if w.report.vectors.insert(target) {
                        let handler = Mapping {
                            handler: Some(vectors.len()),
                            ..Mapping::default()
                        };
                        w.edge(
                            root(target),
                            target,
                            Path {
                                m: handler,
                                ..Path::default()
                            },
                            w.empty(),
                        );
                    }
                }
                w.note(out.bank);
                if let Flow::Call { ret } = done.flow {
                    if map.link_depth() != 0 {
                        after.links = links.push(path.links, ret, map.link_depth());
                    } else {
                        if map.scoped_returns() {
                            let id = entries.len() + 1;
                            let target = match done.exit {
                                Exit::To(t) => t,
                                _ => pc,
                            };
                            after.links = *entries.entry((target, m.bank)).or_insert(id);
                        }
                        if calls.insert((ret, m.handler, after.links, path.links))
                            && map.scoped_returns()
                        {
                            for (from, saved, st) in known
                                .get(&(ret, m.handler, after.links))
                                .into_iter()
                                .flatten()
                            {
                                w.edge(
                                    *from,
                                    ret,
                                    Path {
                                        links: path.links,
                                        ..*saved
                                    },
                                    st.clone(),
                                );
                            }
                        }
                    }

                    if let Some(s) = map.source(ret, m.bank) {
                        if map.continuation_roots() && queued.insert((ret, s, m.handler)) {
                            w.agenda.defer((ret, s, m.bank, m.handler));
                        }
                        w.report.returns.insert(Site {
                            source: s,
                            addr: ret as u32,
                        });
                    }
                }
                if let Some(t) = f.resume {
                    w.edge(
                        site,
                        t,
                        Path {
                            m: Mapping {
                                bank: m.bank,
                                handler: m.handler,
                                ..Mapping::default()
                            },
                            ..Path::default()
                        },
                        w.empty(),
                    )
                }
                let finite = map.finite_transfers();
                let targets = match &done.exit {
                    Exit::Dyn(v) if finite => v.elems(),
                    _ => None,
                };
                let returning = map.link_depth() != 0 && matches!(done.flow, Flow::Return);
                let caller = if returning {
                    links.pop(path.links)
                } else {
                    None
                };
                if let Some(ts) = &targets
                    && !returning
                {
                    w.report.tables.entry(site).or_default().extend(ts);
                }
                let mut other = None;
                if matches!(done.exit, Exit::Select { .. }) {
                    let mut taken = done.state.clone();
                    w.report.bounded += u64::from(map.refine(f, true, &mut taken.regs));
                    w.report.bounded += u64::from(map.refine(f, false, &mut done.state.regs));
                    other = Some(taken);
                }
                let key = (site, m.handler, path.guessed);
                let ordinary_return = matches!(done.flow, Flow::Return) && !f.interrupt_return;
                let mut go = |t, state| {
                    let mut after = after;
                    if ordinary_return && caller.is_none_or(|(ret, _)| ret != t) {
                        resolved.insert((key, t));
                    }
                    if map.scoped_returns() && ordinary_return {
                        known.entry((t, m.handler, path.links)).or_default().push((
                            site,
                            after,
                            State::clone(&state),
                        ));
                        let mut matched = false;
                        for &(_, _, _, parent) in calls.range(
                            (t, m.handler, path.links, 0)..=(t, m.handler, path.links, usize::MAX),
                        ) {
                            matched = true;
                            after.links = parent;
                            w.edge(site, t, after, State::clone(&state));
                        }
                        if matched {
                            return;
                        }
                    }
                    if returning {
                        after.links = caller.filter(|(ret, _)| *ret == t).map_or(0, |(_, id)| id);
                    }
                    if finite
                        && matches!(done.flow, Flow::Call { .. })
                        && map.code(t as u32)
                        && let Some(source) = map.source(t, out.bank)
                    {
                        w.report.entries.insert(Site {
                            source,
                            addr: t as u32,
                        });
                    }
                    if map.leaves_source(pc, t, m.bank, instruction_bank) {
                        w.report
                            .misses
                            .entry(site)
                            .or_default()
                            .insert(Miss::Changed);
                    } else {
                        w.edge(site, t, after, state)
                    }
                };
                if let Some(ts) = targets {
                    for t in ts {
                        go(u64::from(t), done.state.clone());
                    }
                    continue;
                }
                match done.exit {
                    Exit::To(t) => go(t, done.state),
                    Exit::Select { taken, not_taken } => {
                        go(taken, other.unwrap());
                        go(not_taken, done.state)
                    }
                    Exit::Dyn(_) if f.interrupt_return => {}
                    Exit::Dyn(_) if returning => {
                        if let Some((ret, _)) = caller {
                            go(ret, done.state);
                        }
                        if caller.is_none() || dispatches.contains(&key) {
                            w.report.unmatched_returns.insert(site);
                        }
                    }
                    Exit::Dyn(_) => {
                        if let Some(slot) = map.pointer(f) {
                            pointers
                                .reads
                                .push((site, slot, after, done.state, BTreeSet::new()));
                            continue;
                        }
                        if let Some(i) = m.handler
                            && !matches!(done.flow, Flow::Return)
                        {
                            next[i].all = true
                        }
                        if matches!(done.flow, Flow::Return) {
                            if dispatches.contains(&key) {
                                w.report.miss(site, Miss::Computed, path.guessed);
                            }
                            banks
                                .entry((m.handler, path.links))
                                .or_default()
                                .insert(out.bank);
                        } else {
                            w.report.miss(site, Miss::Computed, path.guessed);
                        }
                    }
                }
            }
            w.report.steps = w.agenda.steps();
            if w.agenda.truncated() {
                w.report.truncated = true;
                w.report.keys = w.agenda.joins();
                return w.report;
            }
            pointers.resolve(&mut w);
            let mut modes = Vec::new();
            if map.separate_interrupt_banks() {
                modes.extend(w.modes.difference(&entered).copied().map(Some));
                entered.extend(&w.modes);
            } else if irq != w.ambient {
                irq = w.ambient;
                modes.push(irq.flatten());
            }
            for bank in modes {
                for (i, &pc) in vectors.iter().enumerate() {
                    w.handler(i, pc, bank);
                }
            }
            for &(pc, handler, callee, parent) in &calls {
                for &bank in banks.get(&(handler, callee)).into_iter().flatten() {
                    if seen.insert((pc, bank, handler, parent)) {
                        w.edge(
                            root(pc),
                            pc,
                            Path {
                                m: Mapping {
                                    bank,
                                    handler,
                                    ..Mapping::default()
                                },
                                links: parent,
                                ..Path::default()
                            },
                            w.empty(),
                        )
                    }
                }
            }
            {
                let mut ready = w.agenda.ready();
                ready.sort_unstable();
                for (pc, source, bank, handler) in ready {
                    let site = Site {
                        addr: pc as u32,
                        source,
                    };
                    let reached = match handler {
                        Some(i) => handler_code.contains(&(site, i)),
                        None => w.report.code.contains_key(&site),
                    };
                    if !reached {
                        w.edge(
                            root(pc),
                            pc,
                            Path {
                                m: Mapping {
                                    bank,
                                    handler,
                                    ..Mapping::default()
                                },
                                ..Path::default()
                            },
                            w.empty(),
                        );
                    }
                }
            }
            if !w.agenda.pending() {
                for table in map.table_roots(&w.report) {
                    for target in table.targets {
                        if recovered.insert((table.bank, target)) {
                            w.edge(
                                table.site,
                                target.into(),
                                Path {
                                    m: Mapping {
                                        bank: table.bank,
                                        ..Mapping::default()
                                    },
                                    ..Path::default()
                                },
                                w.empty(),
                            );
                        }
                        w.report
                            .tables
                            .entry(table.site)
                            .or_default()
                            .insert(target);
                    }
                }
                if !w.agenda.pending() {
                    break;
                }
            }
        }
        pointers.finish(&mut w, &mut next);
        if effects == next
            || (map.precise_interrupt_writes()
                && effects
                    .iter()
                    .zip(&next)
                    .zip(&exposed)
                    .all(|((old, new), live)| {
                        old.frame == new.frame
                            && old.bank == new.bank
                            && old.all == new.all
                            && new.written.is_disjoint(live)
                    }))
        {
            w.report.keys = w.agenda.joins();
            w.report.interrupt_samples = interrupt_samples;
            return w.report;
        }
        for (key @ (site, handler, guessed), target) in resolved {
            let misses = if guessed {
                &w.report.guessed
            } else {
                &w.report.misses
            };
            if calls
                .range((target, handler, 0, 0)..=(target, handler, usize::MAX, usize::MAX))
                .next()
                .is_none()
                || misses
                    .get(&site)
                    .is_some_and(|m| m.contains(&Miss::Outside(target as u32)))
            {
                dispatches.insert(key);
            }
        }
        effects = next;
    }
}
