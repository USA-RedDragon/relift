//! Intellivision code discovery over the lifted CP1610 IR.
//!
//! Program space is the CP1610's 16-bit word address map ([`Image`]): the
//! system ROM image the user gives (at `0x1000`), and the cartridge's
//! memory from the formats crate, with Mattel page-flipped chapters read
//! through the page a path has flipped to and Intellicart bankswitched
//! half-pages through the bank it has written. Paths of abstract states
//! ([`State`]: each register and each written word a known constant, an
//! offset from the path's starting stack pointer, or unknown) run from the
//! roots:
//!
//! * with a system image, the reset and interrupt entry blocks (to `0x1000`
//!   and `0x1004`);
//! * the program start address and, when the flag word asks for it, the
//!   code after the title string, from the cartridge's universal data block
//!   ([`Header`]);
//! * every ISR address a path writes to the ISR vector at `0x0100/0x0101`
//!   (low byte, then high byte, as the EXEC's dispatcher reads it with
//!   `SDBD; MVI@ R4,R7`: jzIntv `doc/programming/interrupts.txt`), entered
//!   as the dispatcher calls it: `R5` holding [`ISR_RETURN`] and the
//!   interrupted address and the dispatcher's seven saved words on the
//!   stack.
//!
//! A call (`JSR Rr`) leaves its return address in `Rr` and nothing else:
//! the instruction after it is reached only when the callee's own return
//! (`JR R5`, `MOVR R5,R7`, `PULR R7` after `PSHR R5`, ...) evaluates to it,
//! so the SDK idiom of argument words after `JSR R5` continues after the
//! words the callee consumed through `@R5++`, never decoding them as code.
//! Each address keeps up to [`Config::states`] distinct states before they
//! are joined, so a subroutine called from a few places returns to each.
//! A return or computed jump whose target is not known, a target with no
//! words, a paged chapter whose page is not known, a bankswitched half-page
//! whose bank is not known, an address reached with different words under
//! two selections and a write of an unknown value to the ISR vector, a flip
//! address or a bank register are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_cp1610::{Cp1610, ENTRY, Entry, Options, SyncPolicy, lift_words, regs};
use relift_ir::Flow;

pub use eval::{ISR_VECTOR, Note, State, Step, Val, step};
pub use image::{
    BANK_REGS, Fetch, HEADER, HEADER_FLAGS, HEADER_START, HEADER_TITLE, Header, Image,
    RUN_AFTER_TITLE, SYSTEM_BASE, SYSTEM_LEN, Select, TITLE_MAX, bank_reg, bank_write, flip_write,
    io_map,
};

/// The reset address.
pub const RESET: u16 = 0x1000;

/// The address the interrupting device gives.
pub const INTERRUPT: u16 = 0x1004;

/// The EXEC dispatcher's return code, the `R5` an ISR is called with.
pub const ISR_RETURN: u16 = 0x1014;

/// The words the interrupt and the EXEC dispatcher push before the ISR
/// runs: the interrupted address, R0, the status word, R1 to R5.
pub const ISR_FRAME: i32 = 8;

/// The lift options discovery and the guest share.
#[must_use]
pub fn options() -> Options {
    Options {
        map: io_map(),
        sync: SyncPolicy::IoStores,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend() -> Cp1610 {
    Cp1610 {
        map: io_map(),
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
            states: 64,
            steps: 2_000_000,
        }
    }
}

/// Why a root is one.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Seed {
    /// The reset entry block (with a system image).
    Reset,
    /// The interrupt entry block (with a system image).
    Interrupt,
    /// The program start address of the header.
    Start,
    /// The code after the title string.
    AfterTitle,
    /// An address written to the ISR vector.
    Isr,
    /// A root the caller gave.
    Extra,
}

/// Why a transfer or write is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed jump whose target is not known.
    Computed,
    /// A return whose address is not known: a callee whose consumption of
    /// its link register discovery could not follow.
    Return,
    /// A target where nothing answers the read.
    NoCode(u16),
    /// A call into the system ROM with no system image: where it returns
    /// depends on the routine.
    System(u16),
    /// A target in a page-flipped chapter whose page is not known.
    Page(u16),
    /// A target in an Intellicart bankswitched half-page whose bank is not
    /// known.
    Banked(u16),
    /// A write of a value not known to the flip address of the chapter.
    Flip(u8),
    /// A write of a value not known to the bank register (`0` for `$40`).
    Switch(u8),
    /// A write of a value not known to the ISR vector.
    Isr,
    /// The words there do not lift.
    Unlifted,
    /// The address was reached with different words under two selections;
    /// one build lifts one instruction per address.
    Overlay,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// The universal data block.
    pub header: Header,
    /// The roots, by block address.
    pub entries: BTreeMap<u64, Seed>,
    /// Each block found: block address (the instruction's, plus
    /// [`relift_cpu_cp1610::DBD`] after SDBD, or an entry's) and instruction length in words.
    pub instructions: BTreeMap<u64, u16>,
    /// The words of each instruction found.
    pub words: BTreeMap<u64, Vec<u16>>,
    /// The chapters and pages code was found in.
    pub pages: BTreeSet<(u8, u8)>,
    /// The bank registers and banks code was found in.
    pub banks: BTreeSet<(u8, u8)>,
    /// The ISR addresses written to the vector.
    pub isrs: BTreeSet<u16>,
    /// The addresses a return went to.
    pub returns: BTreeSet<u16>,
    /// The instructions that return to the interrupted code.
    pub resumes: BTreeSet<u64>,
    /// System ROM addresses control left to with no system image given.
    pub system: BTreeSet<u16>,
    /// Transfers and writes discovery could not follow, by block address.
    pub unresolved: BTreeMap<u64, BTreeSet<Miss>>,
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

    fn miss(&mut self, at: u64, m: Miss) {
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
    seen: BTreeMap<u64, Seen>,
    work: VecDeque<(u64, State)>,
    report: Report,
}

fn isr_root(isr_return: bool) -> State {
    let mut s = State::root();
    s.regs[regs::R6.index()] = Some(Val::S(ISR_FRAME));
    s.stack.insert(0, Val::Resume);
    if isr_return {
        s.regs[regs::R5.index()] = Some(Val::K(ISR_RETURN));
    }
    s
}

fn interrupt_root(isr: Option<u16>) -> State {
    let mut s = State::root();
    s.regs[regs::PC.index()] = Some(Val::Resume);
    if let Some(i) = isr {
        s.mem.insert(ISR_VECTOR, Val::K(i & 0xFF));
        s.mem.insert(ISR_VECTOR + 1, Val::K(i >> 8));
    }
    s
}

impl Walk<'_> {
    fn push(&mut self, at: u64, st: State) {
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

    fn root(&mut self, at: u64, seed: Seed, st: State) {
        self.report.entries.entry(at).or_insert(seed);
        self.push(at, st);
    }

    fn target(&mut self, from: u64, t: u64, st: &State, flow: Flow) {
        if t & !0xFFFF == ENTRY {
            return;
        }
        let a = (t & 0xFFFF) as u16;
        if Image::in_system(a) && !self.img.has_system() {
            self.report.system.insert(a);
            if matches!(flow, Flow::Call { .. }) {
                self.report.miss(from, Miss::System(a));
            }
            return;
        }
        match self.img.fetch(a, &st.sel) {
            Fetch::Word(_) => {
                if flow == Flow::Return {
                    self.report.returns.insert(a);
                }
                self.push(t, st.clone());
            }
            Fetch::Absent => self.report.miss(from, Miss::NoCode(a)),
            Fetch::Page(_) => self.report.miss(from, Miss::Page(a)),
            Fetch::Bank(_) => self.report.miss(from, Miss::Banked(a)),
        }
    }

    fn found(&mut self, pc: u64, st: &State) {
        let real = (pc & 0xFFFF) as u16;
        if pc & !0xFFFF == ENTRY || (Image::in_system(real) && self.img.has_system()) {
            return;
        }
        let chap = (real >> 12) as u8;
        if self.img.chapter_flips(chap)
            && !(chap == 4 && real < 0x4800)
            && let Some(p) = st.sel.pages[usize::from(chap)]
        {
            self.report.pages.insert((chap, p));
        }
        if let Fetch::Word(_) = self.img.fetch(real, &st.sel) {
            let r = bank_reg(real);
            let probe = Select {
                pages: st.sel.pages,
                banks: [None; 32],
            };
            if self.img.fetch(real, &probe) == Fetch::Bank(r)
                && let Some(b) = st.sel.banks[usize::from(r)]
            {
                self.report.banks.insert((r, b));
            }
        }
    }

    fn run(&mut self) {
        while let Some((pc, st)) = self.work.pop_front() {
            if self.report.steps >= self.cfg.steps {
                self.report.truncated = true;
                return;
            }
            self.report.steps += 1;
            let entry = pc & !0xFFFF == ENTRY;
            let words = if entry {
                Vec::new()
            } else {
                self.img.window((pc & 0xFFFF) as u16, &st.sel)
            };
            let Ok(l) = lift_words(&words, pc, &self.opts) else {
                self.report.miss(pc, Miss::Unlifted);
                continue;
            };
            let used = words[..usize::from(l.len).min(words.len())].to_vec();
            match self.report.words.get(&pc) {
                Some(w) if *w != used => {
                    self.report.miss(pc, Miss::Overlay);
                    continue;
                }
                Some(_) => {}
                None => {
                    self.report.words.insert(pc, used);
                }
            }
            self.report.instructions.insert(pc, l.len);
            self.found(pc, &st);
            let s = step(&l.block, &st, self.img);
            for n in &s.notes {
                match n {
                    Note::Flip(c) => self.report.miss(pc, Miss::Flip(*c)),
                    Note::Switch(r) => self.report.miss(pc, Miss::Switch(*r)),
                    Note::Isr => self.report.miss(pc, Miss::Isr),
                    Note::IsrWritten => {
                        if let Some(i) = s.state.isr() {
                            self.report.isrs.insert(i);
                        }
                    }
                }
            }
            let flow = l.block.exit.flow;
            for n in &s.next {
                match n {
                    Some(t) if *t == eval::RESUME => {
                        self.report.resumes.insert(pc);
                    }
                    Some(t) => self.target(pc, *t, &s.state, flow),
                    None if flow == Flow::Return => self.report.miss(pc, Miss::Return),
                    None => self.report.miss(pc, Miss::Computed),
                }
            }
        }
    }
}

/// Discovers the code of `img` from its roots and the `extra` roots.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut w = Walk {
        img,
        opts: options(),
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report {
            header: img.header(),
            ..Report::default()
        },
    };
    if img.has_system() {
        w.root(Entry::Reset.addr(), Seed::Reset, State::root());
    }
    let h = w.report.header;
    for (a, seed) in [(h.start, Seed::Start), (h.after_title, Seed::AfterTitle)] {
        if let Some(a) = a {
            let st = State::root();
            if let Fetch::Word(_) = img.fetch(a, &st.sel) {
                w.root(u64::from(a), seed, st);
            } else if !(Image::in_system(a) && img.has_system()) {
                w.report.miss(u64::from(HEADER), Miss::NoCode(a));
            }
        }
    }
    for r in extra {
        w.root(u64::from(*r), Seed::Extra, State::root());
    }
    let mut seeded: BTreeSet<u16> = BTreeSet::new();
    let mut bare = false;
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let new: Vec<u16> = w.report.isrs.difference(&seeded).copied().collect();
        for i in &new {
            seeded.insert(*i);
            if img.has_system() {
                w.root(
                    Entry::Interrupt.addr(),
                    Seed::Interrupt,
                    interrupt_root(Some(*i)),
                );
                continue;
            }
            let st = isr_root(true);
            if let Fetch::Word(_) = img.fetch(*i, &st.sel) {
                w.root(u64::from(*i), Seed::Isr, st);
            } else {
                w.report.system.insert(*i);
            }
        }
        if w.work.is_empty() && seeded.is_empty() && img.has_system() && !bare {
            bare = true;
            w.root(
                Entry::Interrupt.addr(),
                Seed::Interrupt,
                interrupt_root(None),
            );
        }
        if w.work.is_empty() {
            break;
        }
    }
    w.report
}
