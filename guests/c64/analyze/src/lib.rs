//! Commodore 64 code discovery over the lifted 6510 IR.
//!
//! The address space is banked ([`Image`]): the PLA decides from the 6510
//! port's LORAM, HIRAM and CHAREN lines and the cartridge's EXROM and GAME
//! lines which part answers an address (RAM, BASIC, KERNAL, character ROM,
//! ROML, ROMH, the I/O area), and the runtime's `rl_c64_source` numbers
//! them ([`Source`]). Paths of abstract states (each register, each byte of
//! zero page, the stack page and the OS vector page, and the port's two
//! registers a known constant or unknown) run from the seeds:
//!
//! - the RESET, NMI and IRQ entry blocks, which read their vectors from the
//!   KERNAL (or the Ultimax cartridge's ROMH);
//! - the `SYS` target of a program's BASIC stub, else its load address
//!   unless that is `$0801`;
//! - a cartridge's autostart vectors at `$8000` and `$8002` when the
//!   `CBM80` signature follows;
//! - the KERNAL jump table, `$FF81-$FFF3`, when a KERNAL is present;
//! - `extra` roots the caller names.
//!
//! Stores to `$00` and `$01` set the port, so the mode is known after the
//! KERNAL's own `$2F` and `$37`; a store through an unknown address forgets
//! it. A target under a known mode is found in the one source that shows
//! there; under an unknown mode it is found in every source that can show
//! there (and listed in [`Report::all_modes`]). Each instruction is keyed by
//! its address and its source, so the same address in RAM and in the KERNAL
//! is two instructions. An indirect `JMP` or an entry block whose pointer
//! is in RAM is followed through every value any path stores there: the
//! OS vectors at `$0300-$03FF` and the hardware vectors at `$FFFA-$FFFF`;
//! a store through an address known only to lie in a range makes the
//! pointer unknown. `RTS` goes where the stack says, otherwise back to the
//! instruction after one of the calls found. The NMI and IRQ entries start
//! from every mode seen. Any other transfer with no known target, code in
//! the I/O area, the character ROM, nothing, or RAM bytes the image does
//! not hold, an instruction that does not lift and an instruction in a ROM
//! that changes the mode and goes on in another source are reported, never
//! run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_mos6502::{ENTRY, Entry, Options, SyncPolicy, Variant, lift_bytes};
use relift_ir::Flow;

pub use eval::{RAM_LEN, State, Step, Write, is_vector, step};
pub use image::{
    CartError, Image, LINES_ALL, ROM_8K, Region, SRC_BASIC, SRC_CHAR, SRC_IO, SRC_KERNAL, SRC_OPEN,
    SRC_RAM, SRC_ROMH, SRC_ROML, Source, io_map, lines_of, region,
};

/// The CPU: the MOS 6510, the NMOS 6502 core with the port at `$0000`.
pub const VARIANT: Variant = Variant::Mos6510;

/// The interrupt entries the guest lifts, in [`Entry`] order.
pub const ENTRIES: [Entry; 3] = [Entry::Irq, Entry::Nmi, Entry::Reset];

/// The signature after a cartridge's autostart vectors, at `$8004`.
pub const CBM80: [u8; 5] = [0xC3, 0xC2, 0xCD, 0x38, 0x30];

/// The first and last entry of the KERNAL's jump table.
pub const JUMP_TABLE: (u16, u16) = (0xFF81, 0xFFF3);

/// The lift options discovery and the guest share; `ultimax` for a
/// cartridge in Ultimax mode.
#[must_use]
pub fn options(ultimax: bool) -> Options {
    Options {
        map: io_map(ultimax),
        sync: SyncPolicy::IoStores,
        variant: VARIANT,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend(ultimax: bool) -> relift_cpu_mos6502::Mos6502 {
    let mut fe = relift_cpu_mos6502::Mos6502::with_variant(io_map(ultimax), VARIANT);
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
            states: 64,
            steps: 2_000_000,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target where the image has no code bytes: the I/O area, the
    /// character ROM, nothing, a ROM the image set lacks, RAM it does not
    /// load.
    NoCode(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// An instruction in a ROM that changes the port and goes to an address
    /// its own ROM has bytes at but another source now shows: a direct
    /// transfer inside the unit would run the wrong code.
    SourceSwitch,
}

/// A code location: the address and where its bytes come from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The source, as `rl_c64_source` numbers it.
    pub src: Source,
    /// The CPU address.
    pub addr: u16,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found, with its bytes.
    pub code: BTreeMap<Loc, Vec<u8>>,
    /// The sources code was found in.
    pub sources: BTreeSet<Source>,
    /// Targets found in every source that can show there because the mode
    /// was not known.
    pub all_modes: BTreeSet<u16>,
    /// Transfers discovery could not follow, by the instruction's location.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<Loc>,
    /// The targets indirect jumps and entry blocks were resolved to through
    /// stored vectors.
    pub vectors: BTreeMap<Loc, BTreeSet<u16>>,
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

#[derive(Default)]
struct Vectors {
    vals: BTreeMap<u16, BTreeSet<u8>>,
    unknown: BTreeSet<u16>,
    spans: Vec<(u16, u16)>,
}

impl Vectors {
    fn record(&mut self, w: Write) {
        match w {
            Write::Byte(a, Some(v)) => {
                self.vals.entry(a).or_default().insert(v);
            }
            Write::Byte(a, None) => {
                self.unknown.insert(a);
            }
            Write::Span(lo, hi) => {
                if !self.spans.contains(&(lo, hi)) {
                    self.spans.push((lo, hi));
                }
            }
        }
    }

    fn byte(&self, a: u16, rom: Option<u8>) -> Option<BTreeSet<u8>> {
        if self.unknown.contains(&a) || self.spans.iter().any(|(lo, hi)| (*lo..=*hi).contains(&a)) {
            return None;
        }
        let mut s = self.vals.get(&a).cloned().unwrap_or_default();
        if a >= 0xFFFA {
            s.extend(rom);
        }
        (!s.is_empty()).then_some(s)
    }

    fn targets(&self, img: &Image, ind: &Indirect) -> Option<Vec<u16>> {
        let rom = |a: u16| img.rom_byte(a, ind.state.lines());
        let lo = self.byte(ind.lo_at, rom(ind.lo_at))?;
        let hi = self.byte(ind.hi_at, rom(ind.hi_at))?;
        if lo.len() * hi.len() > 16 {
            return None;
        }
        Some(
            hi.iter()
                .flat_map(|h| lo.iter().map(move |l| u16::from_le_bytes([*l, *h])))
                .collect(),
        )
    }
}

struct Indirect {
    from: Loc,
    lo_at: u16,
    hi_at: u16,
    state: State,
}

struct Walk<'a> {
    img: &'a Image,
    opts: Options,
    cfg: Config,
    seen: BTreeMap<Key, Seen>,
    work: VecDeque<(u64, State)>,
    report: Report,
    modes: BTreeSet<Option<u8>>,
    vectors: Vectors,
    indirect: Vec<Indirect>,
    returns_pending: Vec<(u16, Option<u8>)>,
    unknown_return_modes: BTreeSet<Option<u8>>,
}

fn real(key: u64) -> u16 {
    (key & 0xFFFF) as u16
}

fn is_entry(key: u64) -> bool {
    key & !0xFFFF == ENTRY
}

fn entry_pointer(at: u64) -> u16 {
    if at == Entry::Nmi.addr() {
        0xFFFA
    } else if at == Entry::Reset.addr() {
        0xFFFC
    } else {
        0xFFFE
    }
}

impl Walk<'_> {
    fn key(&self, at: u64, st: &State) -> Option<Key> {
        if is_entry(at) {
            return Some((SRC_RAM, at));
        }
        Some((self.img.source(real(at), st.lines()?), at))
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
        let known = st.lines();
        let with_bytes: Vec<u8> = self
            .img
            .sources(a, known)
            .into_iter()
            .filter(|(s, _)| *s != SRC_IO && *s != SRC_CHAR && self.img.byte_in(a, *s).is_some())
            .map(|(_, l)| l)
            .collect();
        if with_bytes.is_empty() {
            self.report.miss(from, Miss::NoCode(a));
            return;
        }
        if known.is_none() {
            self.report.all_modes.insert(a);
        }
        for l in with_bytes {
            let s = if known.is_some() {
                st.clone()
            } else {
                st.clone().with_lines(Some(l))
            };
            self.push(t, s);
        }
    }

    fn resolve(&mut self, ind: &Indirect) {
        let Some(ts) = self.vectors.targets(self.img, ind) else {
            return;
        };
        for t in ts {
            if self.report.vectors.entry(ind.from).or_default().insert(t) {
                self.target(ind.from, u64::from(t), &ind.state);
            }
        }
    }

    fn run(&mut self) {
        while let Some((at, st)) = self.work.pop_front() {
            if self.report.steps >= self.cfg.steps {
                self.report.truncated = true;
                return;
            }
            self.report.steps += 1;
            self.modes.insert(st.lines());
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
                self.img.window(real(at), src)
            };
            if bytes.is_empty() {
                self.report.miss(loc, Miss::NoCode(loc.addr));
                continue;
            }
            let Ok(l) = lift_bytes(&bytes, at, &self.opts) else {
                self.report.miss(loc, Miss::Unlifted);
                continue;
            };
            if !is_entry(at) && at <= 0xFFFF {
                let used = bytes[..usize::from(l.len).min(bytes.len())].to_vec();
                self.report.code.insert(loc, used);
                self.report.sources.insert(src);
            }
            let s = step(&l.block, &st, self.img);
            self.modes.insert(s.state.lines());
            for w in &s.writes {
                self.vectors.record(*w);
            }
            let flow = l.block.exit.flow;
            let op = bytes.first().copied().unwrap_or(0);
            if !is_entry(at) {
                if let Flow::Call { ret } = flow {
                    let r = real(ret);
                    self.returns_pending.push((r, st.lines()));
                    let rs = self.img.source(r, st.lines().unwrap_or(LINES_ALL));
                    self.report.returns.insert(Loc { src: rs, addr: r });
                }
                if op == 0x00 && at <= 0xFFFF {
                    let bs = State::unknown().with_lines(st.lines());
                    self.target(loc, u64::from(real(at).wrapping_add(2)), &bs);
                }
            }
            let rom = src != SRC_RAM && !is_entry(at);
            let changed = s.state.lines() != st.lines();
            for n in &s.next {
                match n {
                    Some(t) => {
                        let leaves = changed
                            && rom
                            && !is_entry(*t)
                            && self.img.byte_in(real(*t), src).is_some()
                            && self
                                .img
                                .sources(real(*t), s.state.lines())
                                .iter()
                                .all(|(x, _)| *x != src);
                        if leaves {
                            self.report.miss(loc, Miss::SourceSwitch);
                            continue;
                        }
                        self.target(loc, *t, &s.state);
                    }
                    None if matches!(flow, Flow::Return) && op == 0x40 => {}
                    None if matches!(flow, Flow::Return) => {
                        self.unknown_return_modes.insert(s.state.lines());
                    }
                    None if is_entry(at) => {
                        let p = entry_pointer(at);
                        self.indirect.push(Indirect {
                            from: loc,
                            lo_at: p,
                            hi_at: p.wrapping_add(1),
                            state: s.state.clone(),
                        });
                    }
                    None if op == 0x6C && bytes.len() >= 3 => {
                        let p = u16::from_le_bytes([bytes[1], bytes[2]]);
                        let hi = (p & 0xFF00) | (p.wrapping_add(1) & 0x00FF);
                        self.indirect.push(Indirect {
                            from: loc,
                            lo_at: p,
                            hi_at: hi,
                            state: s.state.clone(),
                        });
                    }
                    None => self.report.miss(loc, Miss::Computed),
                }
            }
        }
    }
}

fn cbm80_vectors(img: &Image) -> Vec<u16> {
    let at = |a: u16| img.byte_in(a, SRC_ROML);
    let sig = (0..5u16).all(|k| at(0x8004 + k) == Some(CBM80[usize::from(k)]));
    if !sig {
        return Vec::new();
    }
    [0x8000u16, 0x8002]
        .into_iter()
        .filter_map(|a| Some(u16::from_le_bytes([at(a)?, at(a + 1)?])))
        .collect()
}

/// Discovers the code of `img` from its seeds (see the crate docs) and the
/// `extra` roots (CPU addresses, run with nothing known).
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut w = Walk {
        img,
        opts: options(img.ultimax()),
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report::default(),
        modes: BTreeSet::new(),
        vectors: Vectors::default(),
        indirect: Vec::new(),
        returns_pending: Vec::new(),
        unknown_return_modes: BTreeSet::new(),
    };
    let from = |addr: u16| Loc { src: SRC_RAM, addr };
    let vectored = img.has_kernal() || img.ultimax();
    if vectored {
        w.push(Entry::Reset.addr(), State::reset());
    }
    let start = if img.ultimax() {
        State::reset()
    } else {
        State::booted()
    };
    for r in img.prg_roots() {
        w.target(from(*r), u64::from(*r), &State::booted());
    }
    for r in cbm80_vectors(img) {
        w.target(from(0x8000), u64::from(r), &start);
    }
    if img.has_kernal() {
        for a in (JUMP_TABLE.0..=JUMP_TABLE.1).step_by(3) {
            w.target(from(a), u64::from(a), &State::booted());
        }
    }
    for r in extra {
        w.target(from(*r), u64::from(*r), &State::unknown());
    }
    let mut entered: BTreeSet<u8> = BTreeSet::new();
    let mut returned: BTreeSet<(u16, Option<u8>)> = BTreeSet::new();
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        if vectored {
            for m in w.modes.clone().into_iter().flatten() {
                if entered.insert(m) {
                    for e in [Entry::Irq, Entry::Nmi] {
                        w.push(e.addr(), State::unknown().with_lines(Some(m)));
                        more = true;
                    }
                }
            }
        }
        let modes: Vec<Option<u8>> = w.unknown_return_modes.iter().copied().collect();
        let sites: Vec<u16> = w.returns_pending.iter().map(|r| r.0).collect();
        for r in sites {
            for m in modes.iter().copied() {
                if returned.insert((r, m)) {
                    w.target(from(r), u64::from(r), &State::unknown().with_lines(m));
                    more = true;
                }
            }
        }
        let pending = std::mem::take(&mut w.indirect);
        for ind in &pending {
            w.resolve(ind);
        }
        w.indirect = pending;
        if !w.work.is_empty() {
            more = true;
        }
        if !more {
            break;
        }
    }
    let rest = std::mem::take(&mut w.indirect);
    for ind in rest {
        if w.vectors.targets(img, &ind).is_none() {
            w.report.miss(ind.from, Miss::Computed);
        }
    }
    w.report
}
