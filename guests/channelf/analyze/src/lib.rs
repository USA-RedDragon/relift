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
//! their own); any other transfer with no known target, a target with no
//! fixed bytes (RAM, missing BIOS) and a write to the multicart's bank
//! register are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_channelf_formats::Board;
use relift_cpu_f8::{Entry, F8, Options, SyncPolicy, lift_bytes};
use relift_ir::Flow;

pub use eval::{PortOut, State, step};
pub use image::{BIOS_LEN, Image, RAM3853, io_map};

/// Where the BIOS enters the cartridge.
pub const CART_ENTRY: u16 = 0x0802;

/// The reset vector.
pub const RESET: u16 = 0x0000;

/// The 3853 port that takes the vector's high byte.
pub const VECTOR_HI_PORT: u8 = 0x0C;

/// The 3853 port that takes the vector's low byte.
pub const VECTOR_LO_PORT: u8 = 0x0D;

/// The multicart's bank register.
pub const BANK_REGISTER: u16 = 0x3000;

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
    /// A write to the multicart's bank register: the other banks' code
    /// is not discovered.
    BankSwitch,
    /// A vector with a byte not known written to a 3853 vector port.
    Vector,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found: address and length.
    pub instructions: BTreeMap<u16, u8>,
    /// Transfers and accesses discovery could not follow, by the address
    /// of the instruction.
    pub unresolved: BTreeMap<u16, BTreeSet<Miss>>,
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
    vec_hi: BTreeSet<Option<u8>>,
    vec_lo: BTreeSet<Option<u8>>,
    returns_pending: Vec<(u16, u16)>,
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
        if t == Entry::Interrupt.addr() {
            return;
        }
        let Ok(a) = u16::try_from(t) else {
            self.report.miss(from, Miss::Computed);
            return;
        };
        if self.img.fixed(a).is_none() {
            self.report.miss(from, Miss::NoCode(a));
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
            let bytes = self.img.window(at);
            let l = match lift_bytes(&bytes, u64::from(at), &self.opts) {
                Ok(l) => l,
                Err(_) => {
                    self.report.miss(at, Miss::Unlifted);
                    continue;
                }
            };
            self.report.instructions.insert(at, l.len as u8);
            let s = step(&l.block, &st, self.img);
            self.note_outs(at, &s.outs);
            if self.img.board == Board::Multi && writes_bank(&l.block, &st, self.img) {
                self.report.miss(at, Miss::BankSwitch);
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
                    Some(t) => self.target(at, *t, &s.state),
                    None if matches!(flow, Flow::Return) => {}
                    None => self.report.miss(at, Miss::Computed),
                }
            }
        }
    }

    fn note_outs(&mut self, at: u16, outs: &[PortOut]) {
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
                self.report.miss(at, Miss::Vector);
            }
            set.insert(o.value);
        }
    }
}

fn writes_bank(block: &relift_ir::Block, st: &State, img: &Image) -> bool {
    use relift_ir::Op;
    let probe = |addr: relift_ir::Value| {
        let mut b = block.clone();
        b.insts.truncate(addr.index() + 1);
        b.exit.next = relift_ir::Next::Dynamic(addr);
        step(&b, st, img).next.first().copied().flatten()
    };
    block.insts.iter().any(|i| match &i.op {
        Op::IoStore { addr, .. } | Op::Store { addr, .. } => {
            probe(*addr) == Some(u64::from(BANK_REGISTER))
        }
        _ => false,
    })
}

/// Discovers the code of `img` from the reset vector, the cartridge entry
/// and `extra` roots.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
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
    };
    let mut roots: Vec<u16> = Vec::new();
    for r in [RESET, CART_ENTRY].into_iter().chain(extra.iter().copied()) {
        if img.fixed(r).is_some() {
            roots.push(r);
        }
    }
    for r in roots {
        w.push(r, State::unknown());
    }
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        for (_, r) in std::mem::take(&mut w.returns_pending) {
            if img.fixed(r).is_some() && !w.seen.contains_key(&r) {
                w.push(r, State::unknown());
                more = true;
            }
        }
        let his: Vec<u8> = w.vec_hi.iter().flatten().copied().collect();
        let los: Vec<u8> = w.vec_lo.iter().flatten().copied().collect();
        for h in &his {
            for l in &los {
                let v = u16::from_be_bytes([*h, *l]);
                if w.report.vectors.insert(v) {
                    if img.fixed(v).is_some() {
                        w.push(v, State::unknown());
                        more = true;
                    } else {
                        w.report.miss(v, Miss::NoCode(v));
                    }
                }
            }
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    w.report
}
