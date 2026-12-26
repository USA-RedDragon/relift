//! Watara Supervision code discovery over the lifted 65SC02 IR.
//!
//! The cartridge is banked space ([`Image`]): the window at `0x8000-0xBFFF`
//! shows the bank bits 5-7 of the system control register `0x2026` select,
//! and the image's last bank is fixed at `0xC000-0xFFFF`, where the vectors
//! are. Paths of abstract states (each register, zero page and stack page
//! byte and the window's bank a known constant or unknown) run from the
//! RESET, NMI and IRQ entry blocks, which read their vectors from the fixed
//! bank. Stores to `0x2026` set the bank; a store through an unknown address
//! forgets it. A target in the window under a known bank is found in that
//! bank; under an unknown bank it is found in every bank the cartridge has,
//! and the runtime's dispatch picks the one the window shows. Each
//! instruction is keyed by its address and its source (the bank, or the fixed region, as the
//! runtime's `sv_code_source` names it), so the same address in two banks is
//! two instructions. `JMP (abs)` and `JMP (abs,X)` reach their targets when
//! the pointer and the index are known; `RTS` when the stack is, otherwise
//! it goes back to the instruction after one of the calls found (each a root
//! of its own). The NMI and IRQ entries start from the join of every state
//! found. Any other transfer with no known target, code below `0x8000`, an
//! instruction that does not lift and an instruction in the window that
//! changes the bank and goes on in the window are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_mos6502::{ENTRY, Entry, Options, SyncPolicy, Variant, lift_bytes};
use relift_ir::Flow;

pub use eval::{Handlers, IN_IRQ, IN_NMI, RAM_LEN, State, Step, step};
pub use image::{
    BANK, FIXED, FIXED_SOURCE, Image, MAX_BANKS, RAM_SOURCE, SYS, Source, WINDOW, io_map,
};

/// The CPU: the 65SC02 (CMOS instructions, no bit instructions, no WAI or
/// STP).
pub const VARIANT: Variant = Variant::Sc02;

/// The interrupt entries the guest lifts, in [`Entry`] order.
pub const ENTRIES: [Entry; 3] = [Entry::Irq, Entry::Nmi, Entry::Reset];

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
        variant: VARIANT,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend() -> relift_cpu_mos6502::Mos6502 {
    let mut fe = relift_cpu_mos6502::Mos6502::with_variant(io_map(), VARIANT);
    fe.sync = SyncPolicy::IoStores;
    fe
}

/// Discovery limits.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Distinct states kept at one block before they are joined.
    pub states: usize,
    /// Blocks run before discovery gives up.
    pub steps: usize,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            states: 16,
            steps: 2_000_000,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target below `0x8000` (work RAM, VRAM, registers, open bus): code
    /// there is not in the cartridge's bytes.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// An instruction in the window that changes the bank and goes on in
    /// the window, where the next instruction comes from the new bank.
    WindowSwitch,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `sv_code_source` names it.
    pub src: Source,
    /// The CPU address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The banks window code was found in.
    pub banks: BTreeSet<Source>,
    /// Window targets found under every bank because the bank was not
    /// known.
    pub all_banks: BTreeSet<u16>,
    /// Transfers discovery could not follow, by the instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<Loc>,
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

    fn miss(&mut self, at: Loc, m: Miss) {
        self.unresolved.entry(at).or_default().insert(m);
    }
}

struct Seen {
    states: Vec<State>,
    joined: Option<State>,
}

type Key = (Source, u64);

struct Walk<'a> {
    img: &'a Image,
    opts: Options,
    cfg: Config,
    seen: BTreeMap<Key, Seen>,
    work: VecDeque<(u64, State)>,
    report: Report,
    ambient: Option<State>,
    returns_pending: Vec<(u16, Option<u8>)>,
    unknown_return_banks: BTreeSet<Option<u8>>,
    handlers: Handlers,
    found: Handlers,
}

fn real(key: u64) -> u16 {
    (key & 0xFFFF) as u16
}

fn is_entry(key: u64) -> bool {
    key & !0xFFFF == ENTRY
}

impl Walk<'_> {
    fn key(&self, at: u64, st: &State) -> Option<Key> {
        if is_entry(at) {
            return Some((RAM_SOURCE, at));
        }
        self.img.source(real(at), st.bank).map(|s| (s, at))
    }

    fn push(&mut self, at: u64, st: State) {
        let Some(key) = self.key(at, &st) else {
            return;
        };
        let limit = self.cfg.states;
        let seen = self.seen.entry(key).or_insert(Seen {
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
        if is_entry(t) || t > 0xFFFF {
            self.push(t, st.clone());
            return;
        }
        let a = real(t);
        if a < WINDOW {
            self.report.miss(from, Miss::NoCode(a));
            return;
        }
        if a < FIXED && st.bank.is_none() {
            self.report.all_banks.insert(a);
            for b in 0..self.img.banks() {
                let mut s = st.clone();
                s.bank = Some(b as u8);
                self.push(t, s);
            }
            return;
        }
        self.push(t, st.clone());
    }

    fn note(&mut self, st: &State) {
        let mut probe = State::unknown();
        probe.bank = st.bank;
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
            let Some((src, _)) = self.key(at, &st) else {
                continue;
            };
            let loc = Loc {
                src,
                addr: real(at),
            };
            let bytes = if is_entry(at) {
                vec![0u8; 8]
            } else {
                self.img.window(real(at), st.bank)
            };
            let l = match lift_bytes(&bytes, at, &self.opts) {
                Ok(l) => l,
                Err(_) => {
                    self.report.miss(loc, Miss::Unlifted);
                    continue;
                }
            };
            if !is_entry(at) && at <= 0xFFFF {
                let used = bytes[..usize::from(l.len).min(bytes.len())].to_vec();
                self.report.code.insert(loc, used);
                if (WINDOW..FIXED).contains(&loc.addr) {
                    self.report.banks.insert(src);
                }
            }
            let s = step(&l.block, &st, self.img, &self.handlers);
            let lost = s.next.iter().any(|n| {
                n.is_none()
                    && !(matches!(l.block.exit.flow, Flow::Return) && bytes.first() == Some(&0x40))
            });
            let stores = if lost {
                (0..RAM_LEN as u16).collect()
            } else {
                s.stores.clone()
            };
            if st.isr & IN_IRQ != 0 {
                self.found.irq.extend(stores.iter().copied());
            }
            if st.isr & IN_NMI != 0 {
                self.found.nmi.extend(stores.iter().copied());
            }
            self.note(&s.state);
            let flow = l.block.exit.flow;
            let op = bytes.first().copied().unwrap_or(0);
            if !is_entry(at) {
                let after = |n: u16| real(at).wrapping_add(n);
                if let Flow::Call { ret } = flow {
                    let r = real(ret);
                    self.returns_pending.push((r, st.bank));
                    if let Some(s) = self.img.source(r, st.bank) {
                        self.report.returns.insert(Loc { src: s, addr: r });
                    }
                }
                if op == 0x00 && at <= 0xFFFF {
                    self.target(loc, u64::from(after(2)), &self.vector_state_with(st.bank));
                }
            }
            let in_window = (WINDOW..FIXED).contains(&loc.addr) && !is_entry(at);
            for n in &s.next {
                match n {
                    Some(t) => {
                        let ta = real(*t);
                        if in_window
                            && s.state.bank != st.bank
                            && !is_entry(*t)
                            && (WINDOW..FIXED).contains(&ta)
                        {
                            self.report.miss(loc, Miss::WindowSwitch);
                            continue;
                        }
                        self.target(loc, *t, &s.state);
                    }
                    None if matches!(flow, Flow::Return) && op == 0x40 => {}
                    None if matches!(flow, Flow::Return) => {
                        self.unknown_return_banks.insert(s.state.bank);
                    }
                    None => self.report.miss(loc, Miss::Computed),
                }
            }
        }
    }

    fn vector_state(&self) -> State {
        self.ambient.clone().unwrap_or_else(State::unknown)
    }

    fn vector_state_with(&self, bank: Option<u8>) -> State {
        let mut s = self.vector_state();
        s.bank = bank;
        s
    }
}

/// Discovers the code of `img` from the RESET, NMI and IRQ entries and the
/// `extra` roots (CPU addresses, run with the window's bank not known).
/// Discovery runs again while the RAM the interrupt handlers store to
/// grows, so every sync point forgets all of it.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut handlers = Handlers::default();
    loop {
        let (report, found) = analyze_with(img, extra, cfg, &handlers);
        let mut next = handlers.clone();
        next.irq.extend(found.irq);
        next.nmi.extend(found.nmi);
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
        unknown_return_banks: BTreeSet::new(),
        handlers: handlers.clone(),
        found: Handlers::default(),
    };
    w.push(Entry::Reset.addr(), State::reset());
    for r in extra {
        let from = Loc {
            src: RAM_SOURCE,
            addr: *r,
        };
        w.target(from, u64::from(*r), &State::unknown());
    }
    let mut vectors: Option<State> = None;
    let mut returned: BTreeSet<(u16, Option<u8>)> = BTreeSet::new();
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        let v = w.vector_state();
        if vectors.as_ref() != Some(&v) {
            vectors = Some(v.clone());
            for (e, isr) in [(Entry::Irq, IN_IRQ), (Entry::Nmi, IN_NMI)] {
                let mut v = v.clone();
                v.isr = isr;
                w.push(e.addr(), v);
                more = true;
            }
        }
        let banks: Vec<Option<u8>> = w.unknown_return_banks.iter().copied().collect();
        let sites: Vec<u16> = w.returns_pending.iter().map(|r| r.0).collect();
        for r in sites {
            for b in banks.iter().copied() {
                if !returned.insert((r, b)) {
                    continue;
                }
                let st = w.vector_state_with(b);
                let from = Loc {
                    src: RAM_SOURCE,
                    addr: r,
                };
                w.target(from, u64::from(r), &st);
                more = true;
            }
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    (w.report, w.found)
}
