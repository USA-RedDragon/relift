//! The 68k walk over the code segments of one database.

use std::collections::{BTreeSet, HashMap, HashSet, VecDeque};
use std::rc::Rc;

use relift_discover::engine::agenda::{Agenda, PathState};
use relift_ir::{Block, Flow, IoMap};
use relift_palm_formats::{Code0, JumpEntry};

use crate::eval::{self, Exit, Rom, State};
use crate::report::{Bank, Origin, Report, TrapSite, Unresolved};
use crate::traps;

/// Where segment windows start in the walk's address space.
pub const SEG_BASE: u32 = 0x0010_0000;
/// The alignment of a segment window.
pub const SEG_ALIGN: u32 = 0x0001_0000;
/// The end of the segment windows.
pub const SEG_END: u32 = 0x00E0_0000;
/// The value of A5 in an application's walk.
pub const A5: u32 = 0x00F0_0000;
/// The stack pointer at each function entry.
pub const STACK: u32 = 0x00F8_0000;
/// The `SysLibTblEntryType` a library's install routine is given.
pub const LIB_ENTRY: u32 = 0x00FC_0000;

const SLOTS: usize = relift_cpu_m68k::regs::DECLS.len();
const USP: usize = 15;
const ISP: usize = 16;
const T1: usize = 17;
const S: usize = 18;
const PSTATE: usize = 26;
const A5_SLOT: usize = 13;
const SCRATCH: [usize; 5] = [0, 1, 2, 8, 9];
const TRAP15: u32 = 47;
const HIST: usize = 8;
const STEPS: usize = 200_000;

struct Insn {
    block: Block,
    len: u16,
    vector: Option<u32>,
    ast: &'static str,
}

/// A code segment at its window.
pub(crate) struct Seg {
    pub bank: Bank,
    pub base: u32,
    pub bytes: Vec<u8>,
}

struct Segs(Vec<Seg>);

impl Rom for Segs {
    fn byte(&self, addr: u32) -> Option<u8> {
        let s = self.find(addr)?;
        self.0[s]
            .bytes
            .get((addr - self.0[s].base) as usize)
            .copied()
    }
}

impl Segs {
    fn find(&self, addr: u32) -> Option<usize> {
        self.0
            .iter()
            .position(|s| addr >= s.base && addr - s.base < s.bytes.len() as u32)
    }
}

type Hist = Vec<(u32, Rc<State>)>;

/// Keep alternatives across joins, including the evidence needed to replay a
/// switch. Only widen a loop against earlier traversals on the same path.
#[derive(Clone, PartialEq, Eq)]
struct Path {
    state: Rc<State>,
    hist: Hist,
    loops: Rc<HashMap<u32, Rc<State>>>,
}

impl PathState for Path {
    type Snapshot = Self;
    fn save(self) -> Self {
        self
    }
    fn load(saved: &Self) -> Self {
        saved.clone()
    }
    fn matches(&self, saved: &Self) -> bool {
        self == saved
    }
    fn include(&mut self, saved: &Self) {
        self.state = Rc::new(self.state.meet(&saved.state));
        self.hist.clear();
    }
    fn merge(&mut self, incoming: Self, _: bool) -> bool {
        let old = self.state.clone();
        self.include(&incoming);
        self.state != old
    }
}

impl Path {
    fn edge(mut self, work: &mut Agenda<u32, Self, ()>, pc: u32, target: u32) {
        let target = target & 0x00FF_FFFF;
        if target <= pc {
            if let Some(prev) = self.loops.get(&target) {
                let joined = self.state.meet(prev);
                if joined != *self.state {
                    self.state = Rc::new(joined);
                    self.hist.clear();
                }
            }
            Rc::make_mut(&mut self.loops).insert(target, self.state.clone());
        }
        work.push(target, self);
    }
}

/// The walk.
pub(crate) struct Walk<'a> {
    segs: Segs,
    code0: Option<&'a Code0>,
    library: bool,
    opts: relift_cpu_m68k::Options,
    cache: HashMap<u32, Option<Rc<Insn>>>,
    work: VecDeque<(usize, u32)>,
    done: HashSet<(usize, u32)>,
    start: Option<(usize, u32)>,
    pub report: &'a mut Report,
}

impl<'a> Walk<'a> {
    /// A walk over `segs`, laid out in windows from [`SEG_BASE`].
    pub(crate) fn new(
        segs: Vec<(Bank, Vec<u8>)>,
        code0: Option<&'a Code0>,
        library: bool,
        report: &'a mut Report,
    ) -> Walk<'a> {
        let mut base = SEG_BASE;
        let mut out = Vec::new();
        for (bank, bytes) in segs {
            let span = (bytes.len() as u32).div_ceil(SEG_ALIGN).max(1) * SEG_ALIGN;
            if base + span > SEG_END {
                report.unresolved.insert(Unresolved {
                    bank,
                    offset: 0,
                    shape: "segment: no room left in the walk's address space".into(),
                });
                continue;
            }
            report.banks.insert(bank, bytes.len() as u32);
            out.push(Seg { bank, base, bytes });
            base += span;
        }
        Walk {
            segs: Segs(out),
            code0,
            library,
            opts: relift_cpu_m68k::Options::new(IoMap::memory()),
            cache: HashMap::new(),
            work: VecDeque::new(),
            done: HashSet::new(),
            start: None,
            report,
        }
    }

    fn seg_of_bank(&self, kind: relift_palm_formats::FourCc, id: u16) -> Option<usize> {
        self.segs
            .0
            .iter()
            .position(|s| s.bank.kind == kind && s.bank.id == id)
    }

    /// Adds an entry at `off` of segment `seg`.
    pub(crate) fn entry(&mut self, seg: usize, off: u32, origin: Origin) {
        let bank = self.segs.0[seg].bank;
        self.report
            .functions
            .entry((bank, off))
            .or_default()
            .origins
            .insert(origin);
        if self.done.insert((seg, off)) {
            self.work.push_back((seg, off));
        }
    }

    /// Adds the start entry: `off` of `bank`, where the system enters.
    pub(crate) fn start(&mut self, bank: Bank, off: u32) -> bool {
        let Some(s) = self.seg_of_bank(bank.kind, bank.id) else {
            return false;
        };
        self.start = Some((s, off));
        self.entry(s, off, Origin::Start);
        true
    }

    /// Adds the entry `origin` at `bank`, `off`, when the bank is walked
    /// and holds `off`.
    pub(crate) fn entry_in(&mut self, bank: Bank, off: u32, origin: Origin) -> bool {
        match self.seg_of_bank(bank.kind, bank.id) {
            Some(s) if (off as usize) < self.segs.0[s].bytes.len() => {
                self.entry(s, off, origin);
                true
            }
            _ => false,
        }
    }

    /// Walks every entry and every entry found until none is left.
    pub(crate) fn run(&mut self) {
        while let Some((seg, off)) = self.work.pop_front() {
            self.function(seg, off);
        }
    }

    fn lift(&mut self, pc: u32) -> Option<Rc<Insn>> {
        if let Some(i) = self.cache.get(&pc) {
            return i.clone();
        }
        let i = self.lift_uncached(pc);
        self.cache.insert(pc, i.clone());
        i
    }

    fn lift_uncached(&self, pc: u32) -> Option<Rc<Insn>> {
        if pc & 1 != 0 {
            return None;
        }
        let s = self.segs.find(pc)?;
        let seg = &self.segs.0[s];
        let at = (pc - seg.base) as usize;
        let mut b = [0u8; 10];
        let n = (seg.bytes.len() - at).min(10);
        b[..n].copy_from_slice(&seg.bytes[at..at + n]);
        let l = relift_cpu_m68k::lift_bytes(&b, u64::from(pc), &self.opts).ok()?;
        if l.len == 0 || at + usize::from(l.len) > seg.bytes.len() {
            return None;
        }
        Some(Rc::new(Insn {
            ast: relift_cpu_m68k::decode(u16::from_be_bytes([b[0], b[1]])).ast(),
            block: l.block,
            len: l.len,
            vector: l.vector,
        }))
    }

    fn entry_state(&self, start: bool) -> State {
        let mut regs = vec![None; SLOTS];
        regs[USP] = Some(u128::from(STACK));
        regs[ISP] = Some(u128::from(STACK));
        regs[S] = Some(1);
        regs[T1] = Some(0);
        regs[PSTATE] = Some(0);
        if !self.library {
            regs[A5_SLOT] = Some(u128::from(A5));
        }
        let mut st = State {
            regs,
            mem: std::collections::BTreeMap::new(),
        };
        if self.library && start {
            for (i, b) in LIB_ENTRY.to_be_bytes().iter().enumerate() {
                st.mem.insert(STACK + 6 + i as u32, *b);
            }
        }
        st
    }

    fn sp(st: &State) -> Option<u32> {
        let slot = if st.regs[S] == Some(0) { USP } else { ISP };
        st.regs[slot].map(|v| v as u32)
    }

    fn unresolved(&mut self, pc: u32, shape: String) {
        if let Some(s) = self.segs.find(pc) {
            let seg = &self.segs.0[s];
            self.report.unresolved.insert(Unresolved {
                bank: seg.bank,
                offset: pc - seg.base,
                shape,
            });
        }
    }

    fn function(&mut self, seg: usize, off: u32) {
        let base = self.segs.0[seg].base;
        let bank = self.segs.0[seg].bank;
        let start = self.start == Some((seg, off));
        let mut insns: BTreeSet<u32> = BTreeSet::new();
        let mut size = 0u32;
        let mut work = Agenda::<u32, Path, ()>::new(STEPS, true, 0, STEPS as u64);
        work.push(
            base + off,
            Path {
                state: Rc::new(self.entry_state(start)),
                hist: Vec::new(),
                loops: Rc::default(),
            },
        );
        while let Some((pc, mut path)) = work.pop() {
            let st = path.state.clone();
            if self.segs.find(pc) != Some(seg) {
                self.unresolved(pc, "flow leaves the segment".into());
                continue;
            }
            let Some(insn) = self.lift(pc) else {
                self.unresolved(pc, "undecodable instruction".into());
                continue;
            };
            let mut len = u32::from(insn.len);
            if insn.vector == Some(TRAP15) {
                len += 2;
            }
            if insns.insert(pc) {
                size += len;
                self.report
                    .instructions
                    .insert((bank, pc - base), len as u8);
            }
            if insn.vector == Some(TRAP15) {
                if let Some(next) = self.trap(pc, &st) {
                    path.state = Rc::new(clobber(&st));
                    path.hist.clear();
                    path.edge(&mut work, pc, next);
                }
                continue;
            }
            if let Some(v) = insn.vector {
                self.unresolved(pc, format!("{}: exception vector {v}", insn.ast));
                continue;
            }
            let hist = &mut path.hist;
            hist.push((pc, st.clone()));
            if hist.len() > HIST {
                hist.remove(0);
            }
            let d = eval::run(&insn.block, &st, &self.segs);
            if d.fault {
                continue;
            }
            match d.flow {
                Flow::Call { ret } => {
                    match d.exit {
                        Exit::To(t) => self.call(pc, t, insn.ast),
                        _ => match self.enumerate(hist, seg) {
                            Some(ts) => {
                                for t in ts {
                                    self.call(pc, t, insn.ast);
                                }
                            }
                            None => {
                                self.unresolved(pc, format!("{}: call target not known", insn.ast))
                            }
                        },
                    }
                    path.state = Rc::new(clobber(&st));
                    path.hist.clear();
                    path.edge(&mut work, pc, ret as u32);
                }
                Flow::Return => {
                    if self.library
                        && start
                        && let Some(t) = st.read(LIB_ENTRY, 4)
                    {
                        self.dispatch_table(eval::bus(t));
                    }
                }
                Flow::Jump => match d.exit {
                    Exit::To(t) => {
                        let t = t & 0x00FF_FFFF;
                        if self.segs.find(t) == Some(seg) {
                            path.state = Rc::new(d.state);
                            path.edge(&mut work, pc, t);
                        } else if !self.far(pc, t, Origin::Jump) {
                            self.unresolved(
                                pc,
                                format!("{}: jump outside code ({t:#X})", insn.ast),
                            );
                        }
                    }
                    Exit::Select { taken, not_taken } => {
                        path.state = Rc::new(d.state);
                        path.clone().edge(&mut work, pc, not_taken);
                        path.edge(&mut work, pc, taken);
                    }
                    Exit::Unknown => match self.enumerate(hist, seg) {
                        Some(ts) => {
                            path.state = Rc::new(d.state);
                            path.hist.clear();
                            for t in ts {
                                path.clone().edge(&mut work, pc, t);
                            }
                        }
                        None => self.unresolved(pc, format!("{}: jump target not known", insn.ast)),
                    },
                },
                _ => self.unresolved(pc, format!("{}: trap flow", insn.ast)),
            }
        }
        if work.truncated() {
            self.unresolved(base + off, "function: walk step limit".into());
        }
        if let Some(f) = self.report.functions.get_mut(&(bank, off)) {
            f.size = size;
        }
    }

    /// A transfer to `t` outside the current segment: another segment or
    /// the jump table. Returns false when `t` is neither.
    fn far(&mut self, _pc: u32, t: u32, origin: Origin) -> bool {
        if let Some(s) = self.segs.find(t) {
            let off = t - self.segs.0[s].base;
            self.entry(s, off, origin);
            return true;
        }
        if let Some((bank, off)) = self.jump_table_target(t) {
            return self.entry_in(bank, off, origin);
        }
        false
    }

    fn call(&mut self, pc: u32, t: u32, ast: &str) {
        let t = t & 0x00FF_FFFF;
        if !self.far(pc, t, Origin::Call) {
            self.unresolved(pc, format!("{ast}: call outside code ({t:#X})"));
        }
    }

    /// The routine of the jump table entry a call to `t` enters (the
    /// entry's instruction, 2 bytes past its start).
    fn jump_table_target(&self, t: u32) -> Option<(Bank, u32)> {
        if self.library {
            return None;
        }
        let jt = self.code0?.jump_table.as_ref()?;
        let first = A5.checked_add(jt.a5_offset)?;
        let rel = t.checked_sub(first)?.checked_sub(2)?;
        if rel % 8 != 0 {
            return None;
        }
        let e = jt.entries.get((rel / 8) as usize)?;
        entry_target(*e, self)
    }

    fn trap(&mut self, pc: u32, st: &State) -> Option<u32> {
        let word = self.segs.byte(pc + 2).zip(self.segs.byte(pc + 3));
        let Some((hi, lo)) = word else {
            self.unresolved(pc, "TRAP #15: no trap word".into());
            return None;
        };
        let trap = u16::from_be_bytes([hi, lo]);
        let s = self.segs.find(pc)?;
        let bank = self.segs.0[s].bank;
        let base = self.segs.0[s].base;
        self.report.traps.insert(TrapSite {
            bank,
            offset: pc - base,
            trap,
        });
        if let Some(cb) = traps::callback(trap) {
            self.callback(pc, st, cb);
        }
        if traps::no_return(trap) {
            return None;
        }
        Some(pc + 4)
    }

    fn callback(&mut self, pc: u32, st: &State, cb: traps::Callback) {
        let name = traps::name(cb.trap).unwrap_or("trap");
        let Some(sp) = Self::sp(st) else {
            self.unresolved(pc, format!("TRAP {name}: stack not known"));
            return;
        };
        if let Some((o, want)) = cb.when {
            match st.read(sp + o, 2) {
                Some(v) if v as u16 == want => {}
                Some(_) => return,
                None => {
                    self.unresolved(pc, format!("TRAP {name}: argument at {o} not known"));
                    return;
                }
            }
        }
        let p = st.read(sp + cb.offset, 4).map(|v| v as u32 & 0x00FF_FFFF);
        if cb.arm {
            return;
        }
        match p {
            Some(t) if self.far(pc, t, Origin::Callback(cb.trap)) => {}
            Some(t) => self.unresolved(pc, format!("TRAP {name}: callback outside code ({t:#X})")),
            None => self.unresolved(pc, format!("TRAP {name}: callback not known")),
        }
    }

    fn dispatch_table(&mut self, t: u32) {
        let Some(s) = self.segs.find(t) else {
            return;
        };
        let rd = |a: u32| -> Option<u32> {
            Some(u32::from(u16::from_be_bytes([
                self.segs.byte(a)?,
                self.segs.byte(a + 1)?,
            ])))
        };
        let Some(first) = rd(t + 2) else { return };
        if first < 4 || first % 2 != 0 {
            self.unresolved(t, "dispatch table: bad first entry offset".into());
            return;
        }
        let base = self.segs.0[s].base;
        let mut entries = Vec::new();
        for i in 0..(first / 2 - 1) {
            if let Some(o) = rd(t + 2 + 2 * i) {
                entries.push((i as u16, t + o - base));
            }
        }
        for (i, off) in entries {
            if (off as usize) < self.segs.0[s].bytes.len() {
                self.entry(s, off, Origin::Dispatch(i));
            }
        }
    }

    /// The targets of a computed transfer whose address depends on one
    /// data register that a check on the path bounds: the path's last
    /// instructions are run again with each value 0-255 of the register,
    /// keeping the values for which every branch goes where the path went.
    fn enumerate(&mut self, hist: &[(u32, Rc<State>)], seg: usize) -> Option<BTreeSet<u32>> {
        for i in (0..hist.len()).rev() {
            for r in 0..8 {
                if hist[i].1.regs[r].is_some() {
                    continue;
                }
                if let Some(t) = self.try_reg(hist, i, r, seg) {
                    return Some(t);
                }
            }
        }
        None
    }

    fn try_reg(
        &mut self,
        hist: &[(u32, Rc<State>)],
        i: usize,
        r: usize,
        seg: usize,
    ) -> Option<BTreeSet<u32>> {
        let mut targets = BTreeSet::new();
        let mut infeasible = 0;
        for k in 0..=255u128 {
            let mut s = (*hist[i].1).clone();
            s.regs[r] = Some(k);
            let mut feasible = true;
            let mut target = None;
            for j in i..hist.len() {
                let insn = self.lift(hist[j].0)?;
                let d = eval::run(&insn.block, &s, &self.segs);
                if j + 1 < hist.len() {
                    match d.exit {
                        Exit::To(t) if t & 0x00FF_FFFF == hist[j + 1].0 => {}
                        Exit::Select { .. } => {}
                        _ => {
                            feasible = false;
                            break;
                        }
                    }
                } else if let Exit::To(t) = d.exit {
                    target = Some(t & 0x00FF_FFFF);
                }
                s = d.state;
            }
            if !feasible {
                infeasible += 1;
                continue;
            }
            match target {
                Some(t) if t & 1 == 0 && self.segs.find(t) == Some(seg) => {
                    targets.insert(t);
                }
                _ => return None,
            }
        }
        (infeasible > 0 && !targets.is_empty()).then_some(targets)
    }
}

fn entry_target(e: JumpEntry, w: &Walk<'_>) -> Option<(Bank, u32)> {
    let (segment, off) = match e {
        JumpEntry::Unloaded { offset, segment } => (segment, u32::from(offset)),
        JumpEntry::Loaded { segment, target } => (segment, target),
        JumpEntry::Other(_) => return None,
    };
    let s = w.seg_of_bank(relift_palm_formats::app::CODE, segment)?;
    ((off as usize) < w.segs.0[s].bytes.len()).then_some((w.segs.0[s].bank, off))
}

/// The state after a call: the scratch registers and flags not known.
fn clobber(st: &State) -> State {
    let mut s = st.clone();
    for r in SCRATCH {
        s.regs[r] = None;
    }
    for (r, v) in s.regs.iter_mut().enumerate().take(SLOTS).skip(19) {
        if r != PSTATE {
            *v = None;
        }
    }
    s
}

/// The routine of every jump table entry, as entries.
pub(crate) fn jump_table_entries(w: &mut Walk<'_>) {
    let Some(jt) = w.code0.and_then(|c| c.jump_table.as_ref()) else {
        return;
    };
    let targets: Vec<(usize, Option<(Bank, u32)>)> = jt
        .entries
        .iter()
        .enumerate()
        .map(|(i, e)| (i, entry_target(*e, w)))
        .collect();
    for (i, t) in targets {
        match t {
            Some((bank, off)) => {
                w.entry_in(bank, off, Origin::JumpTable(i as u16));
            }
            None => {
                if let Some(s) = w.seg_of_bank(relift_palm_formats::app::CODE, 1) {
                    let bank = w.segs.0[s].bank;
                    w.report.unresolved.insert(Unresolved {
                        bank,
                        offset: 0,
                        shape: format!("jump table entry {i}: no segment routine"),
                    });
                }
            }
        }
    }
}
