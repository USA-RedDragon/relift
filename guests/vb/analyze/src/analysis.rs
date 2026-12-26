//! The discovery driver: paths of states from the roots, merged per address
//! and calls, widened when they keep changing.

use std::collections::{BTreeSet, HashMap, VecDeque};

use relift_cpu_v810::{Bus, Options, SyncPolicy, Variant, lift_bytes};
use relift_ir::Flow;

use crate::eval::{self, Done, Exit, State};
use crate::image::{Image, RESET, ROOT_STACK, io_map, vector_roots};
use crate::report::{Report, UnresolvedKind};

/// The most calls a path keeps.
const FRAMES_MAX: usize = 8;
/// Visits of one key after which its states are widened.
const WIDEN_AFTER: u32 = 8;

/// What discovery may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Blocks evaluated at most.
    pub budget: u64,
}

impl Default for Config {
    fn default() -> Config {
        Config { budget: 2_000_000 }
    }
}

/// The lift options discovery and the guest share: the NVC under the
/// console's address map and its 16-bit bus.
#[must_use]
pub fn options() -> Options {
    let mut o = Options::new(io_map(), Variant::Nvc);
    o.sync = SyncPolicy::IoStores;
    o.bus = Bus::Halves;
    o
}

/// Discovers the code of the cartridge image `rom` from the reset vector
/// and every other vector slot.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    analyze_from(rom, RESET, &vector_roots(), config)
}

type Key = (u32, Vec<u32>);

struct Run<'a> {
    img: Image<'a>,
    opts: Options,
    states: HashMap<Key, (State, u32)>,
    work: VecDeque<(u32, State)>,
    report: Report,
}

fn is_reti(word: [u8; 4]) -> bool {
    u16::from_le_bytes([word[0], word[1]]) >> 10 == 0b01_1001
}

fn bcond(word: [u8; 4]) -> Option<u32> {
    let h = u16::from_le_bytes([word[0], word[1]]);
    (h >> 13 == 0b100).then_some(u32::from((h >> 9) & 0xF))
}

impl Run<'_> {
    fn push(&mut self, pc: u32, st: State) {
        let key = (pc, st.frames.clone());
        let next = match self.states.get(&key) {
            None => (st, 0),
            Some((old, n)) => {
                let j = if *n >= WIDEN_AFTER {
                    old.widen(&st)
                } else {
                    old.join(&st)
                };
                if j == *old {
                    return;
                }
                (j, n + 1)
            }
        };
        self.work.push_back((pc, next.0.clone()));
        self.states.insert(key, next);
    }

    fn miss(&mut self, at: u32, k: UnresolvedKind) {
        self.report.unresolved.entry(at).or_default().insert(k);
    }

    fn target(&mut self, from: u32, t: u64) -> Option<u32> {
        if t > 0xFFFF_FFFF || t & 1 != 0 {
            self.miss(from, UnresolvedKind::Unmapped);
            return None;
        }
        let t = t as u32;
        if Image::in_wram(t) {
            self.miss(from, UnresolvedKind::Ram);
            return None;
        }
        if self.img.fetch(t).is_none() {
            self.miss(from, UnresolvedKind::Unmapped);
            return None;
        }
        Some(t)
    }

    fn table(&mut self, pc: u32, ts: &[u64]) {
        self.report
            .tables
            .insert(pc, ts.iter().map(|t| *t as u32).collect());
    }

    fn step(&mut self, pc: u32, st: State) {
        let Some(word) = self.img.fetch(pc) else {
            self.miss(pc, UnresolvedKind::Unmapped);
            return;
        };
        let l = match lift_bytes(&word, u64::from(pc), &self.opts) {
            Ok(l) if !l.illegal => l,
            _ => {
                self.miss(pc, UnresolvedKind::Lift);
                return;
            }
        };
        self.report.instructions.insert(pc, l.len as u8);
        let d: Done = eval::run(&self.img, &l.block, &st);
        let after = pc.wrapping_add(l.len);
        let out = d.state.clone();
        match (d.flow, d.exit) {
            (Flow::Call { .. }, Exit::Unknown) => {
                self.miss(pc, UnresolvedKind::Call);
                self.push(after, d.state);
            }
            (Flow::Call { .. }, Exit::To(ts)) => {
                if ts.len() > 1 {
                    self.table(pc, &ts);
                }
                let mut s = out;
                s.frames.push(after);
                if s.frames.len() > FRAMES_MAX {
                    s.frames.remove(0);
                }
                for t in ts {
                    if let Some(t) = self.target(pc, t) {
                        self.report.entries.insert(t);
                        self.push(t, s.clone());
                    }
                }
            }
            (Flow::Return, exit) => {
                let ts = match exit {
                    Exit::To(ts) => ts,
                    Exit::Unknown => match out.frames.last() {
                        Some(r) => vec![u64::from(*r)],
                        None if is_reti(word) => Vec::new(),
                        None => {
                            self.miss(pc, UnresolvedKind::Return);
                            Vec::new()
                        }
                    },
                };
                for t in ts {
                    let mut s = out.clone();
                    if s.frames.last().is_some_and(|r| u64::from(*r) == t) {
                        s.frames.pop();
                    } else {
                        s.frames.clear();
                    }
                    if let Some(t) = self.target(pc, t) {
                        self.push(t, s);
                    }
                }
            }
            (_, Exit::Unknown) => self.miss(pc, UnresolvedKind::Jump),
            (_, Exit::To(ts)) => {
                if ts.len() > 2 || (ts.len() == 2 && !d.split) {
                    self.table(pc, &ts);
                }
                let cond = if d.split { bcond(word) } else { None };
                for (i, t) in ts.iter().enumerate() {
                    let mut s = out.clone();
                    if let (Some(c), Some(p)) = (cond, d.state.cmp.as_ref())
                        && let Some(v) = eval::bound(&d.state, p, c, i == 0)
                    {
                        s.regs[p.reg.index()] = v;
                        self.report.stats.bounded += 1;
                    }
                    if let Some(t) = self.target(pc, *t) {
                        self.push(t, s);
                    }
                }
            }
        }
    }
}

/// Discovers code from `reset` (registers unknown) and from each of
/// `handlers` (registers unknown, the stack at [`ROOT_STACK`]).
#[must_use]
pub fn analyze_from(rom: &[u8], reset: u32, handlers: &[u32], config: Config) -> Report {
    let mut run = Run {
        img: Image::new(rom),
        opts: options(),
        states: HashMap::new(),
        work: VecDeque::new(),
        report: Report::default(),
    };
    let roots: BTreeSet<u32> = std::iter::once(reset)
        .chain(handlers.iter().copied())
        .collect();
    for &r in &roots {
        if run.img.fetch(r).is_none() {
            run.miss(r, UnresolvedKind::Unmapped);
            continue;
        }
        run.report.entries.insert(r);
        let sp = (r != reset).then_some(ROOT_STACK);
        run.push(r, State::unknown(sp));
    }
    while let Some((pc, st)) = run.work.pop_front() {
        if run.report.stats.steps >= config.budget {
            run.report.stats.truncated = true;
            break;
        }
        run.report.stats.steps += 1;
        run.step(pc, st);
    }
    run.report.stats.keys = run.states.len();
    run.report
}
