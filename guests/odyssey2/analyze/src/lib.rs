//! Odyssey 2 / Videopac code discovery over the lifted MCS-48 IR.
//!
//! The BIOS (the 8048's internal 1 KiB at `0x000`) and the cartridge
//! windows (`0x400-0xBFF` and `0xC00-0xFFF`) are one 4 KiB program space
//! ([`Image`]), with the cartridge page the board selects from P1 or its
//! latch. Paths of abstract states (each register, internal RAM byte, P1,
//! the A11 latch of `SEL MB0`/`SEL MB1` and the latch board's page latch a
//! known constant or unknown) run from the reset vector [`RESET`] and the
//! interrupt vectors [`EXTERNAL`] and [`TIMER`]. The BIOS enters the
//! cartridge by its own jumps and calls, which discovery follows, so the
//! cartridge's entries are found from the BIOS's code (the public Odyssey 2
//! programming notes). Each instruction is keyed by its address and its
//! source (the BIOS or a cartridge page, as the runtime's `o2_code_source`
//! names it), so the same address in two pages is two instructions. A
//! cartridge target whose page is not known is followed in every page the
//! board has, and a jump or call while A11 is not known under both values;
//! the runtime's dispatch picks the code of the page mapped at run time.
//! Misses on such assumed paths are kept apart ([`Report::guessed`]): those
//! bytes may not be code, and the runtime stops if one is ever reached.
//! Each address keeps up to [`Config::states`] distinct states per source,
//! then joins them, so a subroutine called from a few places returns to
//! each; `JMPP @A` and `MOVP` reach the addresses and bytes of tables at a
//! known page. The interrupt vectors start from the join of P1 and the
//! latch over every state found. A return whose address is not known goes
//! back to the instruction after one of the calls found (all of which are
//! roots of their own). Any other transfer with no known target and an
//! address with no bytes (no BIOS) are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_mcs48::{Entry, Mcs48, Options, Ram, SyncPolicy, lift_bytes, regs};
use relift_ir::{Flow, Op};

pub use eval::{Handlers, IN_EXTERNAL, IN_TIMER, RAM_LEN, State, Step, step};
pub use image::{BIOS_LEN, BIOS_SOURCE, CART_BASE, Image, SPACE, Source, io_map};

/// The reset vector.
pub const RESET: u16 = 0x000;

/// The external interrupt vector (the video chip's interrupt on INT).
pub const EXTERNAL: u16 = 0x003;

/// The timer interrupt vector.
pub const TIMER: u16 = 0x007;

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
        ram: Ram::B64,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend() -> Mcs48 {
    Mcs48 {
        map: io_map(),
        sync: SyncPolicy::IoStores,
        ram: Ram::B64,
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
            states: 24,
            steps: 2_000_000,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target whose bytes are not known: no BIOS or outside program
    /// space.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `o2_code_source` names it.
    pub src: Source,
    /// The program address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The cartridge pages code was found in.
    pub pages: BTreeSet<usize>,
    /// Cartridge targets followed in every page because the page was not
    /// known.
    pub all_pages: BTreeSet<u16>,
    /// Cartridge instructions that write P1 or the page latch, after which
    /// the next instruction comes from the page then mapped.
    pub switches: BTreeSet<Loc>,
    /// Transfers and accesses discovery could not follow, by the
    /// instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// Misses on paths that assume a page or A11 value: kept apart, not
    /// lifted, and a stop if the runtime ever reaches them.
    pub guessed: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<u16>,
    /// Blocks run.
    pub steps: usize,
    /// Discovery stopped at its step budget.
    pub truncated: bool,
}

impl Report {
    /// Whether discovery found every transfer's targets.
    #[must_use]
    pub fn complete(&self) -> bool {
        self.unresolved.is_empty() && !self.truncated
    }

    /// Whether an instruction was found at `addr` in any source.
    #[must_use]
    pub fn has(&self, addr: u16) -> bool {
        self.code.keys().any(|l| l.addr == addr)
    }

    fn miss(&mut self, at: Loc, m: Miss, guess: bool) {
        let set = if guess {
            &mut self.guessed
        } else {
            &mut self.unresolved
        };
        set.entry(at).or_default().insert(m);
    }
}

struct Seen {
    states: Vec<State>,
    joined: Option<State>,
}

struct Walk<'a> {
    img: &'a Image,
    opts: Options,
    cfg: Config,
    seen: BTreeMap<Loc, Seen>,
    work: VecDeque<(u16, State)>,
    report: Report,
    ambient: Option<State>,
    returns_pending: Vec<u16>,
    handlers: Handlers,
    found: Handlers,
}

impl Walk<'_> {
    fn push(&mut self, at: u16, mut st: State) {
        let Some(src) = self.img.source(at, st.page(self.img)) else {
            return;
        };
        if at >= CART_BASE {
            st.assumed = u8::try_from(src).ok();
        }
        let limit = self.cfg.states;
        let seen = self.seen.entry(Loc { src, addr: at }).or_insert(Seen {
            states: Vec::new(),
            joined: None,
        });
        if let Some(j) = &seen.joined {
            let n = j.join(&st);
            if n == *j {
                return;
            }
            seen.joined = Some(n.clone());
            self.work.push_back((at, n));
            return;
        }
        if seen.states.contains(&st) {
            return;
        }
        if seen.states.len() < limit {
            seen.states.push(st.clone());
            self.work.push_back((at, st));
            return;
        }
        let mut j = st;
        for s in &seen.states {
            j = j.join(s);
        }
        seen.joined = Some(j.clone());
        self.work.push_back((at, j));
    }

    fn target(&mut self, from: Loc, t: u64, st: &State) {
        if t == Entry::External.addr() || t == Entry::Timer.addr() {
            return;
        }
        let Ok(a) = u16::try_from(t) else {
            self.report.miss(from, Miss::Computed, st.guess);
            return;
        };
        if (CART_BASE..SPACE).contains(&a) && st.page(self.img).is_none() {
            self.report.all_pages.insert(a);
            for p in 0..self.img.pages() {
                let mut s = st.clone();
                s.assumed = u8::try_from(p).ok();
                s.guess = true;
                if self.img.byte(a, Some(p)).is_some() {
                    self.push(a, s);
                }
            }
            return;
        }
        if self.img.byte(a, st.page(self.img)).is_none() {
            self.report.miss(from, Miss::NoCode(a), st.guess);
            return;
        }
        self.push(a, st.clone());
    }

    fn note(&mut self, st: &State) {
        let mut probe = State::unknown();
        probe.regs[regs::P1.index()] = st.p1().map(u64::from);
        probe.latch = st.latch;
        probe.assumed = st.assumed;
        self.ambient = Some(match &self.ambient {
            Some(a) => a.join(&probe),
            None => probe,
        });
    }

    fn run(&mut self) {
        while let Some((at, st)) = self.work.pop_front() {
            if self.report.steps >= self.cfg.steps {
                self.report.truncated = true;
                return;
            }
            self.report.steps += 1;
            self.note(&st);
            let page = st.page(self.img);
            let Some(src) = self.img.source(at, page) else {
                continue;
            };
            let loc = Loc { src, addr: at };
            let bytes = self.img.window(at, page);
            let l = match lift_bytes(&bytes, u64::from(at), &self.opts) {
                Ok(l) => l,
                Err(_) => {
                    self.report.miss(loc, Miss::Unlifted, st.guess);
                    continue;
                }
            };
            let used = bytes[..usize::from(l.len).min(bytes.len())].to_vec();
            self.report.code.insert(loc, used);
            if at >= CART_BASE
                && let Some(p) = page
            {
                self.report.pages.insert(p);
            }
            let flow = l.block.exit.flow;
            if let Flow::Call { ret } = flow
                && let Ok(r) = u16::try_from(ret)
            {
                self.returns_pending.push(r);
                self.report.returns.insert(r);
            }
            let reads_mb = l
                .block
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::Get(r) if r == regs::MB));
            let states: Vec<State> = if reads_mb && st.mb().is_none() {
                (0..2u64)
                    .map(|v| {
                        let mut s = st.clone();
                        s.regs[regs::MB.index()] = Some(v);
                        s.guess = true;
                        s
                    })
                    .collect()
            } else {
                vec![st]
            };
            for st in states {
                let s = step(&l.block, &st, self.img, &self.handlers);
                let lost = s
                    .next
                    .iter()
                    .any(|n| n.is_none() && !matches!(flow, Flow::Return));
                let stores: BTreeSet<u8> = if lost {
                    (0..RAM_LEN as u8).collect()
                } else {
                    s.stores.clone()
                };
                if st.isr & IN_EXTERNAL != 0 {
                    self.found.external.extend(stores.iter().copied());
                }
                if st.isr & IN_TIMER != 0 {
                    self.found.timer.extend(stores.iter().copied());
                }
                self.note(&s.state);
                if s.paged && at >= CART_BASE {
                    self.report.switches.insert(loc);
                }
                for n in &s.next {
                    match n {
                        Some(t) => self.target(loc, *t, &s.state),
                        None if matches!(flow, Flow::Return) => {}
                        None => self.report.miss(loc, Miss::Computed, st.guess),
                    }
                }
            }
        }
    }

    fn vector_state(&self) -> State {
        let mut s = self.ambient.clone().unwrap_or_else(State::unknown);
        s.regs[regs::MB.index()] = Some(0);
        s
    }
}

/// Discovers the code of `img` from the reset vector, the interrupt vectors
/// and `extra` roots. Discovery runs again while the internal RAM the
/// interrupt handlers store to grows, so every sync point where an
/// interrupt may be taken forgets all of it.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut handlers = Handlers::default();
    loop {
        let (report, found) = analyze_with(img, extra, cfg, &handlers);
        let mut next = handlers.clone();
        next.external.extend(found.external);
        next.timer.extend(found.timer);
        if next == handlers || report.truncated {
            return report;
        }
        handlers = next;
    }
}

fn analyze_with(
    img: &Image,
    extra: &[u16],
    cfg: Config,
    handlers: &Handlers,
) -> (Report, Handlers) {
    let mut w = Walk {
        img,
        opts: options(),
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report::default(),
        ambient: None,
        returns_pending: Vec::new(),
        handlers: handlers.clone(),
        found: Handlers::default(),
    };
    if img.byte(RESET, None).is_some() {
        w.push(RESET, State::reset());
    }
    for r in extra {
        w.push(*r, State::reset());
    }
    let mut vectors: Option<State> = None;
    let mut returned: BTreeSet<u16> = BTreeSet::new();
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        let v = w.vector_state();
        if vectors.as_ref() != Some(&v) {
            vectors = Some(v.clone());
            for (at, isr) in [(EXTERNAL, IN_EXTERNAL), (TIMER, IN_TIMER)] {
                if img.byte(at, None).is_some() {
                    let mut v = v.clone();
                    v.isr = isr;
                    w.push(at, v);
                    more = true;
                }
            }
        }
        for r in std::mem::take(&mut w.returns_pending) {
            if w.seen.keys().any(|l| l.addr == r)
                || (r < CART_BASE && img.byte(r, None).is_none())
                || !returned.insert(r)
            {
                continue;
            }
            let st = w.vector_state();
            let from = Loc {
                src: BIOS_SOURCE,
                addr: r,
            };
            w.target(from, u64::from(r), &st);
            more = true;
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    (w.report, w.found)
}
