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
//! programming notes). Each address keeps up to [`Config::states`]
//! distinct states, then joins them, so a subroutine called from a few
//! places returns to each; `JMPP @A` and `MOVP` reach the addresses and
//! bytes of tables at a known page. The interrupt vectors start from the
//! join of P1 and the latch over every state found. A return whose address
//! is not known goes back to the instruction after one of the calls found
//! (all of which are roots of their own). Any other transfer with no known
//! target, a cartridge address whose page is not known, an address with no
//! bytes (no BIOS) and an address reached with different bytes in two pages
//! are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_mcs48::{Entry, Mcs48, Options, Ram, SyncPolicy, lift_bytes};
use relift_ir::Flow;

pub use eval::{RAM_LEN, State, Step, step};
pub use image::{BIOS_LEN, CART_BASE, Image, SPACE, io_map};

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
    /// A target whose bytes are not known: no BIOS, outside program space,
    /// or a cartridge address whose page is not known.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// The address was reached with different bytes in two cartridge
    /// pages; one build lifts one instruction per address.
    Overlay,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found: address and length.
    pub instructions: BTreeMap<u16, u8>,
    /// The bytes of each instruction found, from the page it was reached in.
    pub bytes: BTreeMap<u16, Vec<u8>>,
    /// The cartridge pages code was found in.
    pub pages: BTreeSet<usize>,
    /// Transfers and accesses discovery could not follow, by the address
    /// of the instruction.
    pub unresolved: BTreeMap<u16, BTreeSet<Miss>>,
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

    fn miss(&mut self, at: u16, m: Miss) {
        self.unresolved.entry(at).or_default().insert(m);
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
    seen: BTreeMap<u16, Seen>,
    work: VecDeque<(u16, State)>,
    report: Report,
    ambient: Option<State>,
    returns_pending: Vec<u16>,
}

impl Walk<'_> {
    fn push(&mut self, at: u16, st: State) {
        let limit = self.cfg.states;
        let seen = self.seen.entry(at).or_insert(Seen {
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

    fn target(&mut self, from: u16, t: u64, st: &State) {
        if t == Entry::External.addr() || t == Entry::Timer.addr() {
            return;
        }
        let Ok(a) = u16::try_from(t) else {
            self.report.miss(from, Miss::Computed);
            return;
        };
        if self.img.byte(a, st.page(self.img)).is_none() {
            self.report.miss(from, Miss::NoCode(a));
            return;
        }
        self.push(a, st.clone());
    }

    fn note(&mut self, st: &State) {
        let mut probe = State::unknown();
        probe.regs[relift_cpu_mcs48::regs::P1.index()] = st.p1().map(u64::from);
        probe.latch = st.latch;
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
            let bytes = self.img.window(at, page);
            let l = match lift_bytes(&bytes, u64::from(at), &self.opts) {
                Ok(l) => l,
                Err(_) => {
                    self.report.miss(at, Miss::Unlifted);
                    continue;
                }
            };
            let used = bytes[..usize::from(l.len).min(bytes.len())].to_vec();
            match self.report.bytes.get(&at) {
                Some(b) if *b != used => {
                    self.report.miss(at, Miss::Overlay);
                    continue;
                }
                Some(_) => {}
                None => {
                    self.report.bytes.insert(at, used);
                }
            }
            if at >= CART_BASE
                && let Some(p) = page
            {
                self.report.pages.insert(p);
            }
            self.report.instructions.insert(at, l.len as u8);
            let s = step(&l.block, &st, self.img);
            self.note(&s.state);
            let flow = l.block.exit.flow;
            if let Flow::Call { ret } = flow
                && let Ok(r) = u16::try_from(ret)
            {
                self.returns_pending.push(r);
                self.report.returns.insert(r);
            }
            for n in &s.next {
                match n {
                    Some(t) => self.target(at, *t, &s.state),
                    None if matches!(flow, Flow::Return) => {}
                    None => self.report.miss(at, Miss::Computed),
                }
            }
        }
    }

    fn vector_state(&self) -> State {
        let mut s = self.ambient.clone().unwrap_or_else(State::unknown);
        s.regs[relift_cpu_mcs48::regs::MB.index()] = Some(0);
        s
    }
}

/// Discovers the code of `img` from the reset vector, the interrupt vectors
/// and `extra` roots.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut w = Walk {
        img,
        opts: options(),
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report::default(),
        ambient: None,
        returns_pending: Vec::new(),
    };
    if img.byte(RESET, None).is_some() {
        w.push(RESET, State::reset());
    }
    for r in extra {
        w.push(*r, State::reset());
    }
    let mut vectors: Option<State> = None;
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        let v = w.vector_state();
        if vectors.as_ref() != Some(&v) {
            vectors = Some(v.clone());
            for at in [EXTERNAL, TIMER] {
                if img.byte(at, None).is_some() {
                    w.push(at, v.clone());
                    more = true;
                }
            }
        }
        for r in std::mem::take(&mut w.returns_pending) {
            if !w.seen.contains_key(&r) {
                let st = w.vector_state();
                if img.byte(r, st.page(img)).is_some() {
                    w.push(r, st);
                    more = true;
                }
            }
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    w.report
}
