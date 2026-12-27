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
    pub steps: u64,
    pub truncated: bool,
}
pub struct Fetch {
    pub block: Block,
    pub bytes: Vec<u8>,
    pub interrupt_return: bool,
    pub resume: Option<u64>,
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
}
#[derive(Default, Clone, PartialEq, Eq)]
struct Effect {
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
    m: Mapping,
    prior: &'a [Effect],
    next: &'a mut [Effect],
}
impl<M: Map> Mem for Bus<'_, M> {
    fn load(&mut self, a: &Val, n: u8) -> Val {
        if n == 1
            && let Val::K(a) = a
            && let Some(b) = self.map.byte(*a, self.m.bank)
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
        self.map.write(&mut self.m, range, value);
        if let Some(i) = self.m.handler {
            if let Some(a) = k(a) {
                self.next[i].written.extend(
                    (0..u32::from(n)).filter_map(|x| self.map.ram(a.wrapping_add(x) & mask)),
                )
            } else {
                self.next[i].all = true
            }
        }
    }
}
impl<M: Map> Bus<'_, M> {
    fn sync(&self, st: &mut State) {
        let mask = self.map.masked(self.m, &st.regs);

        for (i, e) in self.prior.iter().enumerate() {
            if mask.checked_shr(i as u32).unwrap_or_default() & 1 == 0
                && (e.all || !e.written.is_empty())
            {
                st.mem.retain(|loc, _| {
                    !e.all && !matches!(loc, Loc::Abs(a) if e.written.contains(a))
                });
                st.facts.mem.clear();
            }
        }
    }
}
struct Sources<'a, M> {
    map: &'a M,
    engine: Engine<'a>,
    contexts: Vec<(u32, Mapping)>,
    report: Report,
    ambient: Option<Option<u32>>,
}
impl<M: Map> Sources<'_, M> {
    fn note(&mut self, b: Option<u32>) {
        self.ambient = Some(match self.ambient {
            Some(old) if old != b => None,
            _ => b,
        })
    }
    fn empty(&self) -> State {
        State {
            regs: self.map.entry(),
            mem: BTreeMap::new(),
            facts: Facts::default(),
        }
    }
    fn edge(&mut self, from: Site, pc: u64, m: Mapping, st: State) {
        if let Some(a) = self.map.insn_addr(pc)
            && !self.map.code(a)
        {
            self.report
                .misses
                .entry(from)
                .or_default()
                .insert(Miss::Outside(a));
            return;
        }
        if self.map.window(pc) && m.bank.is_none() {
            self.report.fanout.insert(pc as u32);
            for b in 0..self.map.banks() {
                self.enqueue(pc, Mapping { bank: Some(b), ..m }, st.clone())
            }
        } else {
            self.enqueue(pc, m, st)
        }
    }
    fn enqueue(&mut self, pc: u64, m: Mapping, st: State) {
        let Some(src) = self.map.source(pc, m.bank) else {
            return;
        };
        let fid = self
            .contexts
            .iter()
            .position(|c| *c == (src, m))
            .unwrap_or_else(|| {
                self.contexts.push((src, m));
                self.contexts.len() - 1
            });
        self.engine.enqueue((fid, pc, ANY_DEPTH, false), st);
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
pub fn discover<M: Map>(
    map: &M,
    reset: (u64, Mapping),
    vectors: &[u64],
    extra: &[u64],
    limits: Limits,
    lifts: Lifts,
) -> Report {
    let mut cache = HashMap::new();
    let mut effects = vec![Effect::default(); vectors.len()];
    loop {
        let mut next = effects.clone();
        let mut w = Sources {
            map,
            engine: Engine::new(
                map,
                Vec::new(),
                Limits {
                    steps: limits.steps,
                },
            ),
            contexts: Vec::new(),
            report: Report::default(),
            ambient: None,
        };
        let root = |pc: u64| Site {
            addr: pc as u32,
            source: map.source(reset.0, reset.1.bank).unwrap_or_default(),
        };
        w.enqueue(reset.0, reset.1, w.empty());
        for &pc in extra {
            w.edge(root(pc), pc, Mapping::default(), w.empty())
        }
        let mut calls = BTreeSet::new();
        let mut banks = BTreeSet::new();
        let mut seen = BTreeSet::new();
        let mut irq = None;
        loop {
            while let Some(k) = w.engine.wl.pop_front() {
                if w.report.steps == limits.steps {
                    w.report.truncated = true;
                    return w.report;
                }
                w.report.steps += 1;
                let (fid, pc, _, _) = k;
                let (source, m) = w.contexts[fid];
                w.note(m.bank);
                let addr = pc as u32 & val::mask(map.aw());
                let site = Site { source, addr };
                let current;
                let fetch = match lifts {
                    Lifts::Retain => cache
                        .entry((source, pc))
                        .or_insert_with(|| map.fetch(pc, m.bank))
                        .as_ref(),
                    Lifts::Stream => {
                        current = map.fetch(pc, m.bank);
                        current.as_ref()
                    }
                };
                let Some(f) = fetch else {
                    w.report
                        .misses
                        .entry(site)
                        .or_default()
                        .insert(Miss::Invalid);
                    continue;
                };
                if map.insn_addr(pc).is_some() {
                    w.report.code.entry(site).or_insert_with(|| f.bytes.clone());
                    if map.window(pc) {
                        w.report.banks.insert(source);
                    }
                }
                let mut bus = Bus {
                    map,
                    block: &f.block,
                    m,
                    prior: &effects,
                    next: &mut next,
                };
                let mut done = eval::run(map, &f.block, &w.engine.states[&k], &mut bus);
                if f.block
                    .insts
                    .last()
                    .is_some_and(|i| matches!(i.op, Op::Sync))
                {
                    bus.sync(&mut done.state);
                }
                let out = bus.m;
                w.note(out.bank);
                if let Flow::Call { ret } = done.flow {
                    calls.insert(ret);
                    if let Some(s) = map.source(ret, m.bank) {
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
                        Mapping {
                            bank: m.bank,
                            ..Mapping::default()
                        },
                        w.empty(),
                    )
                }
                let mut go = |t, state| {
                    if map.window(pc) && m.bank != out.bank && map.window(t) {
                        w.report
                            .misses
                            .entry(site)
                            .or_default()
                            .insert(Miss::Changed);
                    } else {
                        w.edge(site, t, out, state)
                    }
                };
                match done.exit {
                    Exit::To(t) => go(t, done.state),
                    Exit::Select { taken, not_taken } => {
                        go(taken, done.state.clone());
                        go(not_taken, done.state)
                    }
                    Exit::Dyn(_) if f.interrupt_return => {}
                    Exit::Dyn(_) => {
                        if let Some(i) = m.handler {
                            next[i].all = true
                        }
                        if matches!(done.flow, Flow::Return) {
                            banks.insert(out.bank);
                        } else {
                            w.report
                                .misses
                                .entry(site)
                                .or_default()
                                .insert(Miss::Computed);
                        }
                    }
                }
            }
            if irq != w.ambient {
                irq = w.ambient;
                for (i, &pc) in vectors.iter().enumerate() {
                    w.enqueue(
                        pc,
                        Mapping {
                            bank: irq.flatten(),
                            handler: Some(i),
                            masked: 0,
                        },
                        w.empty(),
                    );
                }
            }
            for &pc in &calls {
                for &bank in &banks {
                    if seen.insert((pc, bank)) {
                        w.edge(
                            root(pc),
                            pc,
                            Mapping {
                                bank,
                                ..Mapping::default()
                            },
                            w.empty(),
                        )
                    }
                }
            }
            if w.engine.wl.is_empty() {
                break;
            }
        }
        if effects == next {
            return w.report;
        }
        effects = next;
    }
}
