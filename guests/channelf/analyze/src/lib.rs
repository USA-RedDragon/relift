//! Fairchild Channel F code discovery over the lifted F8 IR.
//!
//! The BIOS PSUs and the cartridge are one 64 KiB space ([`Image`]). Paths
//! of abstract states (each register and scratchpad byte a known constant
//! or unknown) run from the reset vector `0x0000` and from the cartridge
//! entry [`CART_ENTRY`], where the BIOS jumps once it has seen the
//! cartridge's `0x55` at `0x0800` (the public Channel F hardware notes:
//! Sean Riddle's pages, the veswiki). Each address keeps up to
//! [`Config::states`] distinct states, then joins them, so a subroutine
//! called from a few places returns to each, and `PK`, `LR P0,Q` and `POP`
//! reach the addresses the path put in K, Q or PC1, including those read
//! from a table at a known address. On a board with a 3853, the bytes the
//! code writes to the vector ports `0x0C` and `0x0D` give an interrupt
//! handler root. A return whose address is not known goes back to the
//! instruction after one of the calls found (all of which are roots of
//! their own). On the multicart each path also carries the bank register,
//! which stores to `0x3000` set and a store through an unknown address
//! forgets; each instruction is keyed by its address and its source (the
//! bank for the window at `0x0800-0x27FF`, as the runtime's
//! `channelf_code_source` names it), and a window target under an unknown
//! bank is followed in every bank, the runtime's dispatch picking the one
//! the register selects. Misses on such assumed paths are kept apart
//! ([`Report::guessed`]). Any other transfer with no known target and a
//! target with no fixed bytes (RAM, missing BIOS) are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_channelf_formats::Board;
use relift_cpu_f8::{Entry, F8, Options, SyncPolicy, lift_bytes};
use relift_ir::Flow;

pub use eval::{Handlers, PortOut, SCRATCH_LEN, State, step};
pub use image::{
    BANK_REGISTER, BIOS_LEN, FIXED_SOURCE, Image, MULTI_BANKS, MULTI_WINDOW, RAM3853, Source,
    io_map,
};

/// Where the BIOS enters the cartridge.
pub const CART_ENTRY: u16 = 0x0802;

/// The reset vector.
pub const RESET: u16 = 0x0000;

/// The 3853 port that takes the vector's high byte.
pub const VECTOR_HI_PORT: u8 = 0x0C;

/// The 3853 port that takes the vector's low byte.
pub const VECTOR_LO_PORT: u8 = 0x0D;

/// The lift options discovery and the guest share.
#[must_use]
pub fn options(board: Board) -> Options {
    Options {
        map: io_map(board),
        sync: SyncPolicy::IoStores,
    }
}

/// The frontend over the board's map.
#[must_use]
pub fn frontend(board: Board) -> F8 {
    F8 {
        map: io_map(board),
        sync: SyncPolicy::IoStores,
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
    /// A target whose bytes are not fixed (RAM, open bus, no BIOS).
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// A vector with a byte not known written to a 3853 vector port.
    Vector,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `channelf_code_source` names it.
    pub src: Source,
    /// The CPU address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The multicart banks window code was found in.
    pub banks: BTreeSet<Source>,
    /// Window targets followed in every bank because the bank was not
    /// known.
    pub all_banks: BTreeSet<u16>,
    /// Window instructions that may write the bank register, after which
    /// the next instruction comes from the bank then selected.
    pub switches: BTreeSet<Loc>,
    /// Transfers and accesses discovery could not follow, by the
    /// instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// Misses on paths that assume a bank: kept apart, not lifted, and a
    /// stop if the runtime ever reaches them.
    pub guessed: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The interrupt handler roots from the 3853 vector writes.
    pub vectors: BTreeSet<u16>,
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
    vec_hi: BTreeSet<Option<u8>>,
    vec_lo: BTreeSet<Option<u8>>,
    returns_pending: Vec<(u16, u16)>,
    handlers: Handlers,
    found: Handlers,
}

impl Walk<'_> {
    fn push(&mut self, at: u16, st: State) {
        let Some(src) = self.img.source(at, st.bank) else {
            return;
        };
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
        if t == Entry::Interrupt.addr() {
            return;
        }
        let Ok(a) = u16::try_from(t) else {
            self.report.miss(from, Miss::Computed, st.guess);
            return;
        };
        if self.img.banked(a) && st.bank.is_none() {
            self.report.all_banks.insert(a);
            for b in 0..self.img.banks() {
                let b = b as u8;
                if self.img.byte(a, Some(b)).is_some() {
                    let mut s = st.clone();
                    s.bank = Some(b);
                    s.guess = true;
                    self.push(a, s);
                }
            }
            return;
        }
        if self.img.byte(a, st.bank).is_none() {
            self.report.miss(from, Miss::NoCode(a), st.guess);
            return;
        }
        self.push(a, st.clone());
    }

    fn run(&mut self) {
        while let Some((at, st)) = self.work.pop_front() {
            if self.report.steps >= self.cfg.steps {
                self.report.truncated = true;
                return;
            }
            self.report.steps += 1;
            let Some(src) = self.img.source(at, st.bank) else {
                continue;
            };
            let loc = Loc { src, addr: at };
            let bytes = self.img.window_in(at, st.bank);
            let l = match lift_bytes(&bytes, u64::from(at), &self.opts) {
                Ok(l) => l,
                Err(_) => {
                    self.report.miss(loc, Miss::Unlifted, st.guess);
                    continue;
                }
            };
            let used = bytes[..usize::from(l.len).min(bytes.len())].to_vec();
            self.report.code.insert(loc, used);
            if src != FIXED_SOURCE {
                self.report.banks.insert(src);
            }
            let s = step(&l.block, &st, self.img, &self.handlers);
            if st.isr {
                let lost = s
                    .next
                    .iter()
                    .any(|n| n.is_none() && !matches!(l.block.exit.flow, Flow::Return));
                if lost {
                    self.found.scratch.extend(0..SCRATCH_LEN as u8);
                } else {
                    self.found.scratch.extend(s.stores.iter().copied());
                }
            }
            self.note_outs(loc, &s.outs, st.guess);
            if s.banked && src != FIXED_SOURCE {
                self.report.switches.insert(loc);
            }
            let flow = l.block.exit.flow;
            if let Flow::Call { ret } = flow
                && let Ok(r) = u16::try_from(ret)
            {
                self.returns_pending.push((at, r));
                self.report.returns.insert(r);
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

    fn note_outs(&mut self, at: Loc, outs: &[PortOut], guess: bool) {
        if !matches!(self.img.board, Board::Ram3853 | Board::Multi) {
            return;
        }
        for o in outs {
            let set = match o.port {
                VECTOR_HI_PORT => &mut self.vec_hi,
                VECTOR_LO_PORT => &mut self.vec_lo,
                _ => continue,
            };
            if o.value.is_none() {
                self.report.miss(at, Miss::Vector, guess);
            }
            set.insert(o.value);
        }
    }
}

/// Discovers the code of `img` from the reset vector, the cartridge entry
/// and `extra` roots.
/// Discovery runs again while the scratchpad the interrupt handlers
/// store to grows, so every sync point where they may run forgets all of
/// it.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut handlers = Handlers::default();
    loop {
        let (report, found) = analyze_with(img, extra, cfg, &handlers);
        let mut next = handlers.clone();
        next.scratch.extend(found.scratch);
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
        opts: options(img.board),
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report::default(),
        vec_hi: BTreeSet::new(),
        vec_lo: BTreeSet::new(),
        returns_pending: Vec::new(),
        handlers: handlers.clone(),
        found: Handlers::default(),
    };
    for r in [RESET, CART_ENTRY] {
        if img.byte(r, Some(0)).is_some() {
            w.push(r, State::reset());
        }
    }
    for r in extra {
        let from = Loc {
            src: FIXED_SOURCE,
            addr: *r,
        };
        w.target(from, u64::from(*r), &State::unknown());
    }
    let mut returned: BTreeSet<u16> = BTreeSet::new();
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        for (_, r) in std::mem::take(&mut w.returns_pending) {
            if w.seen.keys().any(|l| l.addr == r)
                || (img.fixed(r).is_none() && !img.banked(r))
                || !returned.insert(r)
            {
                continue;
            }
            let from = Loc {
                src: FIXED_SOURCE,
                addr: r,
            };
            w.target(from, u64::from(r), &State::unknown());
            more = true;
        }
        let his: Vec<u8> = w.vec_hi.iter().flatten().copied().collect();
        let los: Vec<u8> = w.vec_lo.iter().flatten().copied().collect();
        for h in &his {
            for l in &los {
                let v = u16::from_be_bytes([*h, *l]);
                if w.report.vectors.insert(v) {
                    let from = Loc {
                        src: FIXED_SOURCE,
                        addr: v,
                    };
                    let st = State {
                        isr: true,
                        ..State::unknown()
                    };
                    w.target(from, u64::from(v), &st);
                    more = true;
                }
            }
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    (w.report, w.found)
}
