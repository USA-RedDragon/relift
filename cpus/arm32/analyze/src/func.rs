//! One function run: the code reachable from an entry without entering
//! another function, with the abstract state at every instruction.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::rc::Rc;
use std::sync::Arc;

use relift_cpu_arm32::decode::Encoding;
use relift_cpu_arm32::lift::{COND_FAIL, LiftError};
use relift_cpu_arm32::regs::{self, Mode};
use relift_ir::{Block, Flow, Next, Op, Value};

use crate::eval::{self, DmaStart, Out};
use crate::image::Image;
use crate::loc::Loc;
use crate::platform::{BiosCall, Dma, Kind};
use crate::report::{
    CopyKind, Edge, EdgeKind, Origin, RamCopy, Swi, Table, Unresolved, UnresolvedKind,
};
use crate::val::{Abs, Base, LR, Psr, Rows, SP, State, Sym};

/// Registers a call to code the analysis cannot see is taken to keep:
/// `r4`-`r11` and the stack pointer (the procedure call standard).
pub(crate) const AAPCS_KEEP: u16 = 0x2FF0;

/// An effect of a callee that depends on its arguments, applied at each
/// call site with the caller's values.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) enum PEffect {
    /// A SWI with `r0`-`r2` in terms of the entry registers.
    Swi(u8, [Abs; 3]),
    /// A word store.
    Store(Abs, Abs),
}

/// The farthest a computed return may go on past its call, in bytes.
const MAX_RETURN_SKIP: u32 = 0x400;
/// The most argument-dependent effects a summary holds.
pub(crate) const MAX_EFFECTS: usize = 256;

/// What a function does for its callers, found by running it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct Summary {
    /// Some path returns to the caller.
    pub returns: bool,
    /// Registers (bits 0-14) equal to their entry value at every return.
    pub keep: u16,
    /// The function jumps to the address in this entry register; with
    /// `true` the jump interworks (`BX`).
    pub via: Option<(u8, bool)>,
    /// Effects that depend on the arguments.
    pub effects: Rc<[PEffect]>,
    /// The function leaves through the word its caller left at this
    /// offset from the entry stack pointer: it ends the caller's frame (a
    /// `BL` to a shared epilogue).
    pub frame_exit: Option<i32>,
    /// No instruction it runs, nor any function it calls, writes the mode,
    /// the interrupt masks, an SPSR or a banked register: the caller keeps
    /// them (a SWI restores them before it returns).
    pub psr: bool,
    /// It, or a function it calls, both loads and stores through
    /// addresses neither constant nor on its stack: it may copy.
    pub writes: bool,
    /// It passes an argument on to a call of such a function: with
    /// constant arguments its run can learn more.
    pub spec: bool,
    /// It returns through an address it computes from its return address
    /// (GCC's Thumb switch helpers, which skip a table of offsets after
    /// the call): a caller resolves where it goes on with its constants.
    pub ret_lr: bool,
}

impl Summary {
    /// The assumption for a function not run yet: it never returns. A
    /// caller is run again once the callee's summary is known.
    pub(crate) fn unknown() -> Summary {
        Summary::new(false, 0x7FFF)
    }

    pub(crate) fn new(returns: bool, keep: u16) -> Summary {
        Summary {
            returns,
            keep,
            via: None,
            effects: Rc::from(Vec::new()),
            frame_exit: None,
            psr: true,
            writes: false,
            spec: false,
            ret_lr: false,
        }
    }

    /// The least summary above both `self` and `o`: what holds on some
    /// path of either holds on the joined one, and what it keeps on every
    /// path of both. A function's summary only moves up across its runs, so
    /// its callers settle; past [`MAX_EFFECTS`] effects, new ones are not
    /// followed.
    pub(crate) fn join(&self, o: &Summary) -> Summary {
        let mut effects: Vec<PEffect> = self.effects.to_vec();
        for e in o.effects.iter() {
            if effects.len() >= MAX_EFFECTS {
                break;
            }
            if !effects.contains(e) {
                effects.push(*e);
            }
        }
        Summary {
            returns: self.returns || o.returns,
            keep: self.keep & o.keep,
            via: self.via.or(o.via),
            effects: if effects.len() == self.effects.len() {
                self.effects.clone()
            } else {
                Rc::from(effects)
            },
            frame_exit: self.frame_exit.or(o.frame_exit),
            psr: self.psr && o.psr,
            writes: self.writes || o.writes,
            spec: self.spec || o.spec,
            ret_lr: self.ret_lr || o.ret_lr,
        }
    }

    /// The assumption for code the analysis cannot see: it returns and
    /// keeps what the procedure call standard keeps.
    pub(crate) fn opaque() -> Summary {
        Summary {
            psr: false,
            ..Summary::new(true, AAPCS_KEEP)
        }
    }
}

/// `a` with the entry registers replaced by their values in `st`.
fn subst(a: Abs, st: &State) -> Abs {
    match a {
        Abs::S(Sym {
            base: Base::Entry(r),
            off,
            align,
        }) => {
            let v = crate::val::add(st.reg(r), off);
            match v {
                Abs::K(x) => Abs::K(x & !((1u128 << align) - 1)),
                Abs::S(s) if align == 0 => Abs::S(s),
                Abs::S(s) => Abs::S(Sym {
                    align: s.align.max(align),
                    ..s
                }),
                _ => Abs::Top,
            }
        }
        Abs::K(_) => a,
        _ => Abs::Top,
    }
}

fn is_param(a: Abs) -> bool {
    matches!(
        a,
        Abs::S(Sym {
            base: Base::Entry(r),
            ..
        }) if r != SP
    )
}

pub(crate) type Lifted = Result<Rc<(Encoding, Block)>, LiftError>;

/// The registers `r0`-`r12` a call passes: every register the callee can
/// read, since code may keep to no calling convention.
pub(crate) type Args = [Abs; 13];

/// What a constant call wrote, by callee and arguments.
pub(crate) type Runs = HashMap<(Loc, Args, bool), Option<Rc<crate::conc::Written>>>;

/// What a run on a caller's constants found: copies, constant stores,
/// RAM-to-RAM moves, IRQ handlers; and the runs on constants it used.
#[derive(Default, PartialEq, Eq)]
pub(crate) struct Special {
    copies: Vec<RamCopy>,
    ptr_stores: Vec<(u32, u32)>,
    ptr_open: Vec<u32>,
    moves: Vec<(u32, u32)>,
    irq: Vec<u32>,
    pub uses: Vec<SpecialKey>,
}

/// A run on a caller's constants: the callee and the arguments.
pub(crate) type SpecialKey = (Loc, Args);

/// A run on a caller's constants: what it found and used, what it
/// started from (the mode, masks and banked registers, and how deep it
/// nests), and whether a fact it used changed since.
pub(crate) struct SpecialRun {
    pub special: Rc<Special>,
    pub deps: Deps,
    pub psr: Psr,
    pub depth: u8,
    pub stale: bool,
}

/// The facts a run used: the functions whose summaries it took, the RAM
/// words whose stored constants it took, the image bytes it read as
/// constants, the RAM addresses it reached code at, and whether it reached
/// RAM no copy holds.
#[derive(Default)]
pub(crate) struct Deps {
    pub callees: Vec<Loc>,
    pub reads: Vec<u32>,
    pub data: Vec<(u32, u8)>,
    pub ram: Vec<u32>,
    pub ram_no_copy: bool,
}

/// The runs on callers' constants, by callee and arguments. A run takes
/// the one found, stale or not; the driver runs the stale ones again once
/// the functions settle.
pub(crate) type Specials = HashMap<SpecialKey, SpecialRun>;

/// Runs `callee` with the constants of `args` from the mode, masks and
/// banked registers `psr`, `depth` runs on constants deep.
pub(crate) fn run_special(
    env: &Env<'_>,
    (callee, args): SpecialKey,
    psr: &Psr,
    depth: u8,
    no_tables: &BTreeSet<Loc>,
) -> (Special, Deps) {
    let mut entry = State::entry(callee.thumb);
    entry.set_psr(psr);
    for (r, a) in args.iter().enumerate() {
        if a.k().is_some() {
            entry.regs[r] = *a;
        }
    }
    let env = Env { depth, ..*env };
    let r = run(&env, callee, entry, no_tables);
    let mut callees: Vec<Loc> = r.edges.iter().map(|e| e.target).collect();
    callees.sort_unstable();
    callees.dedup();
    let mut data = r.data;
    data.sort_unstable();
    data.dedup();
    let deps = Deps {
        callees,
        reads: r.reads.into_iter().collect(),
        data,
        ram: r
            .body
            .keys()
            .filter(|l| l.copy.is_some())
            .map(|l| l.addr)
            .chain(r.outside.iter().map(|l| l.addr))
            .collect(),
        ram_no_copy: r
            .unresolved
            .iter()
            .any(|u| u.kind == UnresolvedKind::RamNoCopy),
    };
    fn set<T: Ord>(mut v: Vec<T>) -> Vec<T> {
        v.sort_unstable();
        v.dedup();
        v
    }
    let sp = Special {
        copies: set(r.copies),
        ptr_stores: set(r.ptr_stores),
        ptr_open: set(r.ptr_open),
        moves: set(r.moves),
        irq: set(r.irq),
        uses: r.specials_used,
    };
    (sp, deps)
}

/// The runs from each reset entry ([`crate::conc::boot`]).
pub(crate) type Boots = HashMap<Loc, Rc<crate::conc::Boot>>;

/// The most store effects a function keeps whose addresses and values
/// differ only in the offsets of their symbols.
const MAX_SHAPE_EFFECTS: usize = 32;

/// `a` with the offset of a symbol dropped.
fn shape(a: Abs) -> Abs {
    match a {
        Abs::S(s) => Abs::S(Sym { off: 0, ..s }),
        _ => a,
    }
}

/// The most instructions a code address candidate's run may reach: data
/// that decodes as instructions for megabytes (text, graphics) goes on
/// without an undefined one, and no function of a program is that large.
const MAX_PROBE_BODY: usize = 1 << 15;

/// How many instructions in a row that only go on to the next one a
/// probe looks at together: each time its run adds that many, it checks
/// what they hold ([`data_like`]). Code of any length passes.
const STRAIGHT_WINDOW: usize = 256;

/// Whether `words`, the encodings of a run of instructions that only go
/// on to the next one, are data that decodes as instructions: text or
/// graphics (most bytes printable ASCII), padding (a quarter or more of
/// the words zero) or, in ARM, half or more of the words under a
/// condition other than always. Compiled code, unrolled as far as it
/// goes, is none of these.
fn data_like(words: &[u32], thumb: bool) -> bool {
    let n = words.len();
    let zero = words.iter().filter(|&&w| w == 0).count();
    let bytes = if thumb { 2 } else { 4 };
    let print = words
        .iter()
        .flat_map(|w| w.to_le_bytes().into_iter().take(bytes))
        .filter(|b| (0x20..0x7f).contains(b))
        .count();
    let conditional = if thumb {
        0
    } else {
        words.iter().filter(|&&w| w >> 28 != 0xE).count()
    };
    4 * zero >= n || 5 * print >= 3 * bytes * n || 2 * conditional >= n
}

/// The most values a DMA address may take for a transfer to make a copy
/// for each.
const MAX_DMA_ALTERNATIVES: u32 = 4;

/// The values of the word `a`: itself when constant, the entries of a
/// bounded index of at most [`MAX_DMA_ALTERNATIVES`], else one unknown.
fn alternatives(a: Abs) -> Vec<Option<u32>> {
    match a {
        Abs::Idx(Rows {
            base, stride, n, ..
        }) if n <= MAX_DMA_ALTERNATIVES => (0..n)
            .map(|i| Some(base.wrapping_add(i.wrapping_mul(stride))))
            .collect(),
        _ => vec![a.k32()],
    }
}

/// How deep runs of a function on its caller's constants nest.
const MAX_SPEC_DEPTH: u8 = 3;

pub(crate) struct Env<'a> {
    pub image: &'a Image<'a>,
    pub summaries: &'a HashMap<Loc, Summary>,
    pub entries: &'a HashSet<Loc>,
    pub ptrs: &'a HashMap<u32, BTreeSet<u32>>,
    /// RAM words discovered code also stores values to that are not
    /// constant: their constant stores are not all they can hold.
    pub open: &'a HashSet<u32>,
    /// The functions the run starts at, with why: the reset entries
    /// ([`Origin::Entry`]) are where a boot runs from.
    pub boot: &'a BTreeMap<Loc, Origin>,
    pub cache: &'a RefCell<HashMap<(Loc, u32), Lifted>>,
    pub runs: &'a RefCell<Runs>,
    /// ROM addresses where a table ends: the bases of the tables
    /// discovered code reads that it also takes as constants, and the
    /// function entries.
    pub stops: &'a BTreeSet<u32>,
    /// How many runs on a caller's constants this run is inside.
    pub depth: u8,
    pub specials: &'a RefCell<Specials>,
    pub boots: &'a RefCell<Boots>,
}

impl Env<'_> {
    /// Lifts `word` at `loc` through the cache: the IT state of a Thumb
    /// instruction follows from the bytes before it, so the location and
    /// word fix the result.
    pub(crate) fn lift(&self, loc: Loc, word: u32) -> Lifted {
        if let Some(l) = self.cache.borrow().get(&(loc, word)) {
            return l.clone();
        }
        let l = self.lift_uncached(loc, word);
        self.cache.borrow_mut().insert((loc, word), l.clone());
        l
    }

    /// Lifts the instruction `word` at `loc` without keeping it.
    pub(crate) fn lift_uncached(&self, loc: Loc, word: u32) -> Lifted {
        self.image
            .lift(loc, word)
            .map(|l| Rc::new((l.enc, relift_ir::simplify(&l.block))))
    }

    fn summary(&self, l: Loc) -> Summary {
        self.summaries
            .get(&l)
            .cloned()
            .unwrap_or_else(Summary::unknown)
    }
}

#[derive(Default)]
pub(crate) struct FnRun {
    pub body: BTreeMap<Loc, u8>,
    pub edges: Vec<Edge>,
    /// The mode, masks, SPSRs and banked registers at each edge, in the
    /// order of `edges`.
    pub edge_psr: Vec<Psr>,
    pub unresolved: Vec<Unresolved>,
    pub data: Vec<(u32, u8)>,
    /// Constant words stored to constant RAM addresses.
    pub ptr_stores: Vec<(u32, u32)>,
    /// Constant RAM words stored a value that is not constant.
    pub ptr_open: Vec<u32>,
    /// Constants stored to constant RAM addresses: the store, address, size
    /// and value.
    pub ram_stores: Vec<(Loc, u32, u8, u32)>,
    /// Words stored to constant RAM addresses that are another RAM word
    /// with one field set to a value not known ([`Base::Field`]): the
    /// store, address, the word's address and the bits it keeps.
    pub field_stores: Vec<(Loc, u32, u32, u32)>,
    pub irq: Vec<u32>,
    pub copies: Vec<RamCopy>,
    pub swis: Vec<Swi>,
    pub tables: Vec<Table>,
    /// RAM words whose stored constants this run jumped through.
    pub reads: BTreeSet<u32>,
    pub summary: Option<Summary>,
    pub peffects: Vec<PEffect>,
    /// Branches inside the function: from, to.
    pub branches: BTreeSet<(Loc, Loc)>,
    /// Jump tables whose check another branch bypasses.
    pub bad_tables: Vec<Loc>,
    /// Thumb code addresses (bit 0 set) read from ROM tables and stored.
    pub escaped: Vec<u32>,
    /// ROM addresses in the image read as constants from ROM words.
    pub refs: Vec<u32>,
    /// The ROM tables read: base and the address after the last entry
    /// read.
    pub tab_reads: Vec<(u32, u32)>,
    /// Some instruction run writes the mode, a mask, an SPSR or a banked
    /// register.
    pub writes_psr: bool,
    /// Computed jumps with the link register set to the next instruction.
    pub linked: BTreeSet<Loc>,
    /// Words a constant call copied from RAM to RAM: destination, source.
    pub moves: Vec<(u32, u32)>,
    /// Some store goes through an address neither constant nor on the
    /// stack.
    pub ptr_store: bool,
    /// Some load does.
    pub ptr_load: bool,
    /// A callee may copy.
    pub writes: bool,
    /// Some call passes an argument on to a callee that writes.
    pub spec: bool,
    /// Code addresses in RAM no copy holds that transfers lead to.
    pub outside: Vec<Loc>,
    /// Stores to constant image addresses: address and size.
    pub image_writes: Vec<(u32, u8)>,
    /// The runs on callers' constants this run took the findings of.
    pub specials_used: Vec<SpecialKey>,
    /// A run under a [`Probe`] stopped: it reached an undefined
    /// instruction or no code, or overlapped what the probe forbids.
    pub rejected: bool,
    /// The instruction that stopped it when any run that reaches it
    /// stops there, whatever its state.
    pub dead_end: Option<Loc>,
}

/// What the run of a code address candidate must not reach: the bytes
/// discovered code reads as data, and the bytes of the instructions found,
/// each with the address and state of the instruction that holds it. The
/// run stops at the first such byte, undefined instruction or transfer to
/// no code, and runs no call on constants, since it only checks.
pub(crate) struct Probe<'a> {
    pub data: &'a HashSet<u32>,
    pub code: &'a HashMap<u32, (u32, bool)>,
    /// The bytes of the instructions found in RAM copies, each with the
    /// copy, address and state of the instruction that holds it: another
    /// copy with the same byte there holds the same code.
    pub ram_code: &'a HashMap<u32, Vec<(u16, u32, bool)>>,
    /// Instructions from which every run reaches a dead end of an
    /// earlier probe.
    pub doomed: &'a HashSet<Loc>,
    /// The verdicts on the callees of probes: whether their own probes
    /// passed.
    pub callees: &'a RefCell<HashMap<Loc, bool>>,
    /// How many probes of callers this one runs inside.
    pub depth: u8,
    /// The instructions earlier probes lifted.
    pub lifts: &'a RefCell<HashMap<(Loc, u32), Lifted>>,
    /// Runs of instructions that only go on to the next one, found by
    /// probes that reached too many of them: state and first address to
    /// the address past the run (or past where its scan stopped).
    pub straight: &'a RefCell<BTreeMap<(bool, u32), u32>>,
}

/// The most instructions a probe keeps lifted for later probes; past it
/// they start over.
const MAX_PROBE_LIFTS: usize = 1 << 20;

/// Whether `block`, the instruction at `l`, only goes on to the next
/// one: it transfers nowhere else and writes neither the program counter
/// nor the state.
pub(crate) fn falls_through(block: &relift_ir::Block, l: Loc) -> bool {
    block.exit.flow == Flow::Jump
        && block.exit.next == relift_ir::Next::Const(u64::from(l.addr.wrapping_add(block.len)))
        && !block
            .insts
            .iter()
            .any(|i| matches!(i.op, relift_ir::Op::Set(r, _) if r == regs::T))
}

/// How many instructions that only go on to the next one follow `loc`
/// (itself one of them), as far as a run probes recorded knows.
fn straight_ahead(p: &Probe<'_>, loc: Loc) -> Option<usize> {
    let runs = p.straight.borrow();
    let (&(thumb, first), &end) = runs.range(..=(loc.thumb, loc.addr)).next_back()?;
    (thumb == loc.thumb && first <= loc.addr && loc.addr < end)
        .then(|| ((end - loc.addr) / loc.size()) as usize)
}

/// How deep the probes of a candidate's callees nest; a callee deeper
/// down passes unchecked.
const MAX_PROBE_DEPTH: u8 = 3;

struct Run<'a> {
    env: &'a Env<'a>,
    entry: Loc,
    out: FnRun,
    rets: Vec<State>,
    states: HashMap<(Loc, Flags), State>,
    merged: HashMap<Loc, State>,
    work: Vec<(Loc, Flags)>,
    changes: HashMap<(Loc, Flags), u32>,
    no_tables: &'a BTreeSet<Loc>,
    probe: Option<&'a Probe<'a>>,
    /// The effects in `out.peffects`, to keep each once.
    peffects: HashSet<PEffect>,
    /// How many store effects of each shape it keeps.
    shapes: HashMap<(Abs, Abs), usize>,
    /// For a probe: the bytes of the instructions it reached and of the
    /// literals it loaded relative to the program counter. Compiled code
    /// never runs its own literal pool, so a probe whose two overlap runs
    /// through data.
    own_code: HashSet<u32>,
    own_literals: HashSet<u32>,
    /// For a probe: how many instructions that only go on to the next one
    /// lead up to each instruction reached.
    straight: HashMap<Loc, usize>,
}

/// The condition flags N, Z, C and V: states with different known flags
/// are kept apart, so a run of instructions under one condition sees the
/// flags its first instruction proved.
type Flags = [Abs; 4];

const FLAG_REGS: [relift_ir::Reg; 4] = [regs::N, regs::Z, regs::C, regs::V];

fn flags(st: &State) -> Flags {
    FLAG_REGS.map(|r| st.regs[r.index()])
}

/// The flag a condition field tests and the value that makes it hold, for
/// the conditions on one flag.
fn cond_flag(c: u32) -> Option<(usize, bool)> {
    (c < 8)
        .then_some(((c >> 1) as usize, c & 1 == 0))
        .map(|(f, v)| {
            let i = [1, 2, 0, 3][f];
            (i, v)
        })
}

/// `st` with the flag of condition `c` set so that it holds (`holds`) or
/// fails; `None` when that contradicts a known flag.
fn refine(st: &State, c: u32, holds: bool) -> Option<State> {
    let Some((i, v)) = cond_flag(c) else {
        return Some(st.clone());
    };
    let want = Abs::K(u128::from(v == holds));
    let r = FLAG_REGS[i].index();
    match st.regs[r] {
        Abs::K(_) if st.regs[r] != want => None,
        _ => {
            let mut s = st.clone();
            s.regs[r] = want;
            Some(s)
        }
    }
}

/// The most entries a table without a bound check is read for.
/// Changes of the state at one instruction in a run before a register that
/// still changes joins to unknown.
const WIDEN_AFTER: u32 = 32768;

const MAX_TABLE: u32 = 4096;

/// The most instructions that leave the flags between the compare that
/// bounds a jump table and the conditional instruction on it.
const MAX_COMPARE_GAP: usize = 8;
/// The most bytes of one table function a writer call is taken to copy
/// when its length is not constant.
const MAX_TABLE_COPY: u32 = 0x1000;

/// The value of a Thumb-2 modified immediate whose `imm12` is
/// `i:imm3:imm8` (`ThumbExpandImm`), `None` for a reserved form.
fn thumb_expand_imm(imm12: u32) -> Option<u32> {
    let b = imm12 & 0xFF;
    if imm12 >> 10 == 0 {
        return match imm12 >> 8 & 3 {
            0 => Some(b),
            1 if b != 0 => Some(b << 16 | b),
            2 if b != 0 => Some(b << 24 | b << 8),
            3 if b != 0 => Some(b << 24 | b << 16 | b << 8 | b),
            _ => None,
        };
    }
    Some((0x80 | (imm12 & 0x7F)).rotate_right(imm12 >> 7))
}

/// Whether `b` takes the state from bit 0 of the address it jumps to
/// (`BX`; on ARMv5 also `BLX` with a register and the loads of the PC):
/// it writes the Thumb bit with bit 0 of a value the target is computed
/// from.
pub(crate) fn interworks(b: &Block) -> bool {
    let Next::Dynamic(target) = b.exit.next else {
        return false;
    };
    let op = |v: Value| b.insts.get(v.index()).map(|i| &i.op);
    let Some(mut t) = b.insts.iter().rev().find_map(|i| match i.op {
        Op::Set(r, v) if r == regs::T => Some(v),
        _ => None,
    }) else {
        return false;
    };
    let kept = |v: Value| matches!(op(v), Some(Op::Get(r)) if *r == regs::T);
    loop {
        match op(t) {
            Some(Op::Extract(x, 0)) => return feeds(b, *x, target),
            Some(Op::Select(_, x, y)) if kept(*y) => t = *x,
            Some(Op::Select(_, x, y)) if kept(*x) => t = *y,
            _ => return false,
        }
    }
}

/// Whether `to` is computed from `from` in `b`.
fn feeds(b: &Block, from: Value, to: Value) -> bool {
    let mut seen = HashSet::new();
    let mut work = vec![to];
    while let Some(v) = work.pop() {
        if v == from {
            return true;
        }
        if seen.insert(v.index())
            && let Some(i) = b.insts.get(v.index())
        {
            work.extend(i.op.operands());
        }
    }
    false
}

/// Whether the instruction at `loc` opens a stack frame, as a function's
/// first instruction does: it saves the link register on the stack, or
/// lowers the stack pointer without storing.
pub(crate) fn opens_frame(image: &Image<'_>, loc: Loc) -> bool {
    let Some(word) = image.fetch(loc) else {
        return false;
    };
    let Ok(l) = image.lift(loc, word) else {
        return false;
    };
    let block = relift_ir::simplify(&l.block);
    let st = State::entry(loc.thumb);
    let out = eval::eval(&block, loc, &st, image, false, None);
    if out.may_skip || !out.may_run {
        return false;
    }
    let saves_lr = out.st.stack.values().any(|v| {
        *v == Abs::S(Sym {
            base: Base::Entry(LR),
            off: 0,
            align: 0,
        })
    });
    let lowers = out.st.reg(SP).stack_off().is_some_and(|o| o < 0);
    saves_lr || lowers && out.st.stack.is_empty()
}

fn plain_return(t: &Abs) -> bool {
    matches!(
        t,
        Abs::S(Sym {
            base: Base::Entry(LR),
            off: 0,
            ..
        })
    )
}

/// Runs the function at `entry`; jumps whose table check failed (in
/// `no_tables`) stay unresolved.
pub(crate) fn run(
    env: &Env<'_>,
    entry: Loc,
    entry_state: State,
    no_tables: &BTreeSet<Loc>,
) -> FnRun {
    run_with(env, entry, entry_state, no_tables, None)
}

/// Runs a code address candidate at `entry` under `probe`.
pub(crate) fn probe(
    env: &Env<'_>,
    entry: Loc,
    no_tables: &BTreeSet<Loc>,
    probe: &Probe<'_>,
) -> FnRun {
    run_with(
        env,
        entry,
        State::entry(entry.thumb),
        no_tables,
        Some(probe),
    )
}

fn run_with<'a>(
    env: &'a Env<'a>,
    entry: Loc,
    entry_state: State,
    no_tables: &'a BTreeSet<Loc>,
    probe: Option<&'a Probe<'a>>,
) -> FnRun {
    let mut r = Run {
        env,
        entry,
        out: FnRun::default(),
        rets: Vec::new(),
        states: HashMap::new(),
        merged: HashMap::new(),
        work: Vec::new(),
        changes: HashMap::new(),
        no_tables,
        probe,
        peffects: HashSet::new(),
        shapes: HashMap::new(),
        own_code: HashSet::new(),
        own_literals: HashSet::new(),
        straight: HashMap::new(),
    };
    r.add(entry, entry_state);
    r.explore();
    if probe.is_none() && env.image.platform.dynamic_caller_mode(entry) {
        r.resume_contexts();
    }
    r.finish()
}

/// Where code at `addr` in `thumb` state is, reached from `from`.
pub(crate) fn locs(
    image: &Image<'_>,
    from: Loc,
    addr: u32,
    thumb: bool,
) -> Result<Vec<Loc>, UnresolvedKind> {
    match image.kind(addr) {
        Kind::Image if image.in_image(addr) => {
            let mut targets = vec![Loc::rom(addr, thumb)];
            if image.is_copyable_image(addr) {
                let loc = |c| Loc {
                    addr,
                    thumb,
                    copy: Some(c),
                };
                if let Some(c) = from.copy.filter(|&c| image.holds(c, addr)) {
                    return Ok(vec![loc(c)]);
                }
                targets.extend(image.copies_at(addr).into_iter().map(loc));
            }
            Ok(targets)
        }
        Kind::Ram => {
            if let Some(c) = from.copy
                && image.holds(c, addr)
            {
                return Ok(vec![Loc {
                    addr,
                    thumb,
                    copy: Some(c),
                }]);
            }
            let cs = image.copies_at(addr);
            if cs.is_empty() {
                return Err(UnresolvedKind::RamNoCopy);
            }
            Ok(cs
                .into_iter()
                .map(|c| Loc {
                    addr,
                    thumb,
                    copy: Some(c),
                })
                .collect())
        }
        Kind::Bios => Err(UnresolvedKind::Bios),
        Kind::Other if image.platform.external(addr) => Ok(Vec::new()),
        _ => Err(UnresolvedKind::OutsideCode),
    }
}

impl Run<'_> {
    fn lift(&self, loc: Loc, word: u32) -> Lifted {
        if self.probe.is_none() {
            return self.env.lift(loc, word);
        }
        if let Some(l) = self.env.cache.borrow().get(&(loc, word)) {
            return l.clone();
        }
        let Some(p) = self.probe else {
            return self.env.lift(loc, word);
        };
        let mut lifts = p.lifts.borrow_mut();
        if lifts.len() >= MAX_PROBE_LIFTS {
            lifts.clear();
        }
        lifts
            .entry((loc, word))
            .or_insert_with(|| self.env.lift_uncached(loc, word))
            .clone()
    }

    fn unresolved(&mut self, at: Loc, kind: UnresolvedKind, detail: String) {
        if self.probe.is_some()
            && matches!(
                kind,
                UnresolvedKind::Undefined | UnresolvedKind::OutsideCode
            )
        {
            self.reject();
        }
        self.out.unresolved.push(Unresolved { at, kind, detail });
    }

    /// Whether the Thumb instruction at `loc` is the second half of a
    /// `BL` with an offset and the halfword before it is no first half:
    /// code only reaches it by falling through from that first half (a
    /// second half with offset zero is a call through `lr`).
    fn lone_bl_suffix(&self, loc: Loc, word: u32, enc: Encoding) -> bool {
        enc == Encoding::BLSUF_T1
            && word & 0x7FF != 0
            && !self
                .env
                .image
                .fetch(Loc {
                    addr: loc.addr.wrapping_sub(2),
                    ..loc
                })
                .is_some_and(|w| w & 0xF800 == 0xF000)
    }

    /// Whether `callee`, called from a probe's run, is code: an entry, or
    /// a callee whose own probe passes.
    fn callee_passes(&self, p: &Probe<'_>, callee: Loc) -> bool {
        if callee.copy.is_some()
            || self.env.entries.contains(&callee)
            || p.depth >= MAX_PROBE_DEPTH
            || callee == self.entry
        {
            return true;
        }
        if let Some(v) = p.callees.borrow().get(&callee) {
            return *v;
        }
        p.callees.borrow_mut().insert(callee, true);
        let inner = Probe {
            depth: p.depth + 1,
            ..*p
        };
        let ok = !probe(self.env, callee, self.no_tables, &inner).rejected;
        p.callees.borrow_mut().insert(callee, ok);
        ok
    }

    /// Records the run of `n` instructions that only go on to the next
    /// one ending at `last`, and how far it goes on past `last`.
    fn note_straight(&self, p: &Probe<'_>, last: Loc, n: usize) {
        if last.copy.is_some() {
            return;
        }
        let size = last.size();
        let first = last.addr.wrapping_sub((n as u32 - 1) * size);
        let mut l = Loc {
            addr: last.addr.wrapping_add(size),
            ..last
        };
        while let Some(w) = self.env.image.fetch(l) {
            let Ok(lifted) = self.lift(l, w) else { break };
            if !falls_through(&lifted.1, l) {
                break;
            }
            l.addr = l.addr.wrapping_add(size);
        }
        p.straight.borrow_mut().insert((last.thumb, first), l.addr);
    }

    /// Whether the byte at `a` of the instruction at `loc`, in a RAM copy,
    /// belongs to another instruction found in a copy that holds the same
    /// byte there.
    fn overlaps_copy_code(&self, p: &Probe<'_>, loc: Loc, a: u32) -> bool {
        let Some(c) = loc.copy else {
            return false;
        };
        let Some(at) = p.ram_code.get(&a) else {
            return false;
        };
        let mine = self.env.image.read(Some(c), a, 1);
        at.iter().any(|&(o, addr, thumb)| {
            (addr, thumb) != (loc.addr, loc.thumb)
                && (o == c || self.env.image.read(Some(o), a, 1) == mine)
        })
    }

    fn dead_end(&mut self, loc: Loc) {
        if self.probe.is_some() {
            self.out.dead_end = Some(loc);
        }
    }

    fn reject(&mut self) {
        self.out.rejected = true;
        self.work.clear();
    }

    /// A successor in a different copy is a checked entry, not part of this body.
    fn succ(&mut self, from: Loc, to: Loc, st: State) {
        if let Some(copy) = self.entry.copy {
            if to.copy != Some(copy) {
                self.tail(from, to, &st);
                return;
            }
            if !self.env.image.holds(copy, to.addr)
                && let Ok(targets) = locs(self.env.image, from, to.addr, to.thumb)
                && !targets.is_empty()
            {
                for target in targets {
                    self.tail(from, target, &st);
                }
                return;
            }
        }
        if to != self.fall_loc(from) {
            self.out.branches.insert((from, to));
        }
        self.add(to, st);
    }

    fn add(&mut self, to: Loc, st: State) {
        match self.merged.get_mut(&to) {
            Some(m) => {
                m.merge(&st, false);
            }
            None => {
                self.merged.insert(to, st.clone());
            }
        }
        let key = (to, flags(&st));
        match self.states.get_mut(&key) {
            Some(old) => {
                let n = self.changes.entry(key).or_default();
                if old.merge(&st, *n >= WIDEN_AFTER) {
                    *n += 1;
                    self.work.push(key);
                }
            }
            None => {
                self.states.insert(key, st);
                self.work.push(key);
            }
        }
    }

    fn fall_loc(&self, loc: Loc) -> Loc {
        self.env.image.next(loc)
    }

    /// The instruction before `l` in this run: the one ending at `l`
    /// among those the run reached, for Thumb-2 code where instructions
    /// are 2 or 4 bytes; otherwise the one a fixed size before.
    fn prev(&self, l: Loc) -> Option<Loc> {
        let short = Loc {
            addr: l.addr.checked_sub(l.size())?,
            ..l
        };
        if !l.thumb || !self.env.image.wide_thumb() {
            return Some(short);
        }
        if self.merged.contains_key(&short) && self.env.image.ilen(short) == 2 {
            return Some(short);
        }
        let long = Loc {
            addr: l.addr.checked_sub(4)?,
            ..l
        };
        if self.env.image.ilen(long) == 4 {
            Some(long)
        } else {
            Some(short)
        }
    }

    fn explore(&mut self) {
        while let Some(key) = self.work.pop() {
            if self.out.rejected {
                break;
            }
            let Some(st) = self.states.get(&key).cloned() else {
                continue;
            };
            self.step(key.0, &st);
        }
    }

    fn resume_contexts(&mut self) {
        let mut added = BTreeSet::new();
        loop {
            let resumes: Vec<_> = self
                .out
                .body
                .keys()
                .filter_map(|&at| {
                    let to = crate::resume::banked_saved_pc(at, &|addr| {
                        let l = Loc { addr, ..at };
                        self.out
                            .body
                            .contains_key(&l)
                            .then(|| self.env.image.fetch(l))
                            .flatten()
                    })?;
                    if self.out.body.contains_key(&to)
                        || self.env.entries.contains(&to)
                        || !self.env.image.platform.owns(to.addr)
                        || self.env.image.fetch(to).is_none()
                        || self
                            .out
                            .data
                            .iter()
                            .any(|&(a, n)| to.addr.wrapping_sub(a) < u32::from(n))
                        || !added.insert(to)
                    {
                        return None;
                    }
                    let mut st = self.merged.get(&at)?.clone();
                    st.forget_reachable_locals();
                    st.clobber((1 << SP) | (1 << LR), false);
                    Some((to, st))
                })
                .collect();
            if resumes.is_empty() {
                break;
            }
            for (to, st) in resumes {
                self.add(to, st);
            }
            self.explore();
        }
    }

    fn step(&mut self, loc: Loc, st: &State) {
        if let Some(p) = self.probe
            && loc.copy.is_none()
            && let Some(ahead) = straight_ahead(p, loc)
            && self.straight.get(&loc).copied().unwrap_or(0) + ahead >= STRAIGHT_WINDOW
        {
            self.reject();
            return;
        }
        if self.probe.is_some_and(|p| p.doomed.contains(&loc)) {
            self.reject();
            return;
        }
        let Some(word) = self.env.image.fetch(loc) else {
            self.dead_end(loc);
            self.unresolved(loc, UnresolvedKind::OutsideCode, "no code bytes".to_owned());
            return;
        };
        let lifted = match self.lift(loc, word) {
            Ok(l) => l,
            Err(e) => {
                self.dead_end(loc);
                self.unresolved(loc, UnresolvedKind::Undefined, e.to_string());
                return;
            }
        };
        let (enc, block) = &*lifted;
        let len = block.len;
        self.out.body.insert(loc, len as u8);
        if self.probe.is_some() {
            let runs_literal = (0..len).any(|i| {
                let a = loc.addr.wrapping_add(i);
                self.own_code.insert(a);
                self.own_literals.contains(&a)
            });
            if runs_literal || self.out.body.len() > MAX_PROBE_BODY {
                self.reject();
                return;
            }
        }
        if let Some(p) = self.probe
            && (self.lone_bl_suffix(loc, word, *enc)
                || (0..len).any(|i| {
                    let a = loc.addr.wrapping_add(i);
                    p.data.contains(&a)
                        || p.code.get(&a).is_some_and(|c| *c != (loc.addr, loc.thumb))
                        || self.overlaps_copy_code(p, loc, a)
                }))
        {
            self.dead_end(loc);
            {
                self.reject();
            }
            return;
        }
        let fall = self.fall_loc(loc);
        let arm_cond = (!loc.thumb && word >> 28 < 0xE && cond_flag(word >> 28).is_some())
            .then_some(word >> 28);
        if let Some(c) = arm_cond {
            if let Some(skip) = refine(st, c, false) {
                self.succ(loc, fall, skip);
            }
            let Some(run) = refine(st, c, true) else {
                return;
            };
            return self.execute(loc, word, *enc, block, &run);
        }
        self.execute(loc, word, *enc, block, st);
    }

    fn execute(&mut self, loc: Loc, word: u32, enc: Encoding, block: &Block, st: &State) {
        let fall = self.fall_loc(loc);
        let literal = eval::pc_relative(enc, word, loc.thumb);
        let out = eval::eval(block, loc, st, self.env.image, literal, None);
        if matches!(enc, Encoding::SVC_A1 | Encoding::SVC_T1) {
            if out.may_skip {
                self.succ(loc, fall, st.clone());
            }
            if !out.may_run {
                return;
            }
            let number = self.env.image.platform.swi_number(word, loc.thumb);
            self.swi(loc, number, st);
            if self.env.image.platform.bios_call(number) != BiosCall::NoReturn {
                let mut s = st.clone();
                for r in &mut s.regs[..4] {
                    *r = Abs::Top;
                }
                self.succ(loc, fall, s);
            }
            return;
        }
        let swi = matches!(block.exit.flow, Flow::Call { .. })
            && block.exit.next == relift_ir::Next::Const(0x08);
        if !swi
            && block
                .insts
                .iter()
                .any(|i| matches!(i.op, relift_ir::Op::Set(r, _) if r.index() >= regs::M.index()))
        {
            self.out.writes_psr = true;
        }
        if let Some(p) = self.probe
            && falls_through(block, loc)
        {
            let n = self.straight.get(&loc).copied().unwrap_or(0) + 1;
            if n.is_multiple_of(STRAIGHT_WINDOW) {
                let size = loc.size();
                let words: Vec<u32> = (0..STRAIGHT_WINDOW as u32)
                    .filter_map(|i| {
                        let back = Loc {
                            addr: loc.addr.wrapping_sub(i * size),
                            ..loc
                        };
                        self.env.image.fetch(back)
                    })
                    .collect();
                if data_like(&words, loc.thumb) {
                    self.note_straight(p, loc, n);
                    self.reject();
                    return;
                }
            }
            let e = self.straight.entry(fall).or_insert(0);
            *e = (*e).max(n);
        }
        if self.probe.is_some() && literal && out.may_run {
            let mut hit = false;
            for &(a, n) in &out.data {
                for i in 0..u32::from(n) {
                    let b = a.wrapping_add(i);
                    self.own_literals.insert(b);
                    hit |= self.own_code.contains(&b);
                }
            }
            if hit {
                self.reject();
                return;
            }
        }
        if out.may_skip {
            self.succ(loc, fall, st.clone());
        }
        if !out.may_run {
            return;
        }
        self.effects(loc, &out);
        let thumb_cond = match enc {
            Encoding::B_T1 => Some((word >> 8) & 0xF),
            Encoding::B_T3 | Encoding::B_T3_ => Some((word >> 6) & 0xF),
            _ => None,
        };
        if let Some(c) = thumb_cond
            && cond_flag(c).is_some()
            && let [Abs::K(taken), Abs::K(_)] = out.targets[..]
        {
            if let Some(s) = refine(&out.st, c, true) {
                let to = Loc {
                    addr: taken as u32,
                    ..loc
                };
                self.succ(loc, to, s);
            }
            if let Some(s) = refine(&out.st, c, false) {
                self.succ(loc, fall, s);
            }
            return;
        }
        let link = Self::linked(&out.st, loc, block.len);
        let bx = interworks(block);
        match out.flow {
            Flow::Call { .. } => {
                for t in out.targets.clone() {
                    self.call(loc, t, &out.st, EdgeKind::Call);
                }
            }
            _ => {
                let computed = matches!(block.exit.next, relift_ir::Next::Dynamic(_));
                for t in out.targets.clone() {
                    self.jump(loc, (enc, computed), bx, t, &out, link);
                }
            }
        }
    }

    /// Whether the link register holds the address after `loc` with the
    /// state bit of `loc`'s state, so a jump from `loc` is a call.
    fn linked(st: &State, loc: Loc, len: u32) -> bool {
        let fall = loc.addr.wrapping_add(len);
        st.reg(LR).k32() == Some(fall | u32::from(loc.thumb))
    }

    fn effects(&mut self, loc: Loc, out: &Out) {
        self.out.data.extend(out.data.iter().copied());
        for &(a, n) in &out.data {
            if n == 4
                && self.env.image.kind(a) == Kind::Image
                && let Some(v) = self.env.image.read(None, a, 4)
                && self.env.image.in_image(v)
            {
                self.out.refs.push(v);
            }
        }
        self.out.ptr_load |= out.ptr_load;
        for &(a, n, v) in &out.stores {
            if a.k().is_none() && a.stack_off().is_none() {
                self.out.ptr_store = true;
            }
            self.image_write(a, n);
            self.ram_store(loc, a, n, v);
            if n == 4 {
                self.store(a, v);
            }
        }
        for d in &out.dma {
            self.dma(loc, d);
        }
    }

    /// A store of `n` bytes at `a`, noted when `a` is a constant address
    /// in the image.
    fn image_write(&mut self, a: Abs, n: u8) {
        if let Some(a) = a.k32()
            && self.env.image.kind(a) == Kind::Image
        {
            self.out.image_writes.push((a, n));
        }
    }

    fn ram_store(&mut self, site: Loc, a: Abs, n: u8, v: Abs) {
        let Some(a) = a.k32().filter(|a| self.env.image.is_ram(*a)) else {
            return;
        };
        match v {
            Abs::K(_) => {
                if let Some(v) = v.k32() {
                    self.out.ram_stores.push((site, a, n, v));
                }
            }
            Abs::S(Sym {
                base: Base::Field { addr, keep },
                off: 0,
                align: 0,
            }) if n == 4 && a.is_multiple_of(4) => {
                self.out.field_stores.push((site, a, addr, keep));
            }
            _ => {}
        }
    }

    /// Keeps the effect `e`, but past [`MAX_SHAPE_EFFECTS`] stores of one
    /// shape: functions that pass each other a pointer moved by a constant
    /// (an interpreter's handlers and its dispatch) would otherwise grow
    /// their effects by one offset each time they run.
    fn peffect(&mut self, e: PEffect) {
        if self.peffects.contains(&e) {
            return;
        }
        if let PEffect::Store(a, v) = e {
            let n = self.shapes.entry((shape(a), shape(v))).or_insert(0);
            if *n >= MAX_SHAPE_EFFECTS {
                return;
            }
            *n += 1;
        }
        if self.peffects.insert(e) {
            self.out.peffects.push(e);
        }
    }

    /// A word store of `v` at `a`.
    fn store(&mut self, a: Abs, v: Abs) {
        if let Abs::Tab(Rows {
            base, stride, n, ..
        }) = v
            && a.stack_off().is_none()
        {
            let es = self.table_entries(base, stride, n, None);
            self.out
                .escaped
                .extend(es.into_iter().filter(|e| e.1).map(|e| e.0 | 1));
            return;
        }
        match (a, v) {
            (Abs::K(a), Abs::K(v)) => {
                let (a, v) = (a as u32, v as u32);
                if self.env.image.is_ram(a) && a % 4 == 0 {
                    self.out.ptr_stores.push((a, v));
                    if self.env.image.platform.irq_vector(a) {
                        self.out.irq.push(v);
                    }
                } else if self.env.image.kind(a) == Kind::Image && a % 4 == 0 {
                    self.out.ptr_stores.push((a, v));
                }
            }
            (a, v) if (is_param(a) || a.k().is_some()) && (is_param(v) || v.k().is_some()) => {
                self.peffect(PEffect::Store(a, v));
            }
            (Abs::K(a), _) => {
                let a = a as u32;
                if self.env.image.is_ram(a) && a.is_multiple_of(4) {
                    self.out.ptr_open.push(a);
                }
            }
            _ => {}
        }
    }

    /// Applies a callee's argument-dependent effects at a call from
    /// `site` with state `st`.
    fn apply(&mut self, site: Loc, effects: &[PEffect], st: &State) {
        for e in effects {
            match *e {
                PEffect::Swi(n, args) => {
                    let args = args.map(|a| subst(a, st));
                    self.swi_args(site, n, args);
                }
                PEffect::Store(a, v) => {
                    let (a, v) = (subst(a, st), subst(v, st));
                    self.image_write(a, 4);
                    self.ram_store(site, a, 4, v);
                    self.store(a, v);
                }
            }
        }
    }

    /// A DMA transfer started at `loc`: a copy for each source and
    /// destination it may have, when they are constants or one of a few
    /// (paths that set different constants before one start).
    fn dma(&mut self, loc: Loc, d: &DmaStart) {
        for src in alternatives(d.src) {
            for dst in alternatives(d.dst) {
                let dma = Dma {
                    channel: d.channel,
                    src,
                    dst,
                    count: d.count.k32(),
                    control: d.control,
                };
                if let Some((src, dst, len)) = self.env.image.platform.dma(&dma) {
                    self.copy(loc, CopyKind::Dma(d.channel), src, dst, len);
                }
            }
        }
    }

    fn copy(&mut self, site: Loc, kind: CopyKind, src: u32, dst: u32, len: u32) {
        if len == 0 || !self.env.image.is_ram(dst) {
            return;
        }
        let Some(bytes) = self.env.image.source(src, len) else {
            return;
        };
        self.out.copies.push(RamCopy {
            site,
            kind,
            src: Some(src),
            dst,
            bytes: Arc::from(bytes),
        });
    }

    fn swi(&mut self, loc: Loc, number: u8, st: &State) {
        self.out.swis.push(Swi { site: loc, number });
        self.swi_args(loc, number, [st.reg(0), st.reg(1), st.reg(2)]);
    }

    fn swi_args(&mut self, loc: Loc, number: u8, args: [Abs; 3]) {
        let call = self.env.image.platform.bios_call(number);
        if !matches!(call, BiosCall::CpuSet | BiosCall::CpuFastSet) {
            return;
        }
        let (Some(src), Some(dst), Some(ctl)) = (args[0].k32(), args[1].k32(), args[2].k32())
        else {
            if args.iter().all(|a| is_param(*a) || a.k().is_some()) {
                self.peffect(PEffect::Swi(number, args));
            }
            return;
        };
        let Some((src, dst, len)) = self.env.image.platform.bios_copy(call, src, dst, ctl) else {
            return;
        };
        let kind = if call == BiosCall::CpuSet {
            CopyKind::CpuSet
        } else {
            CopyKind::CpuFastSet
        };
        self.copy(loc, kind, src, dst, len);
    }

    /// A transfer from `site` to RAM no copy holds: when this function,
    /// run from its entry with no register known, or the program, run from
    /// a reset entry, writes the bytes at `addr` before it reaches `site`
    /// (a copy loop of its own, or a boot that copies code and then calls
    /// it, as an SDK's crt0 does), what it wrote becomes a copy, and the
    /// next run finds the code there.
    fn inline_copy(&mut self, site: Loc, addr: u32) {
        if self.env.depth > 0 || site.copy.is_some() {
            return;
        }
        let mut found: Vec<(u32, Vec<u8>)> = Vec::new();
        if self.env.boot.get(&self.entry) != Some(&Origin::Entry)
            && let Some(w) = crate::conc::run_to(self.env, self.entry, site)
        {
            found = w.ranges;
        }
        if !found
            .iter()
            .any(|(dst, bytes)| addr.wrapping_sub(*dst) < bytes.len() as u32)
        {
            found.extend(self.boot_bytes(site));
        }
        for (dst, bytes) in found {
            if bytes.len() >= 4 && addr.wrapping_sub(dst) < bytes.len() as u32 {
                self.out.copies.push(RamCopy {
                    site,
                    kind: CopyKind::Run,
                    src: None,
                    dst,
                    bytes: Arc::from(bytes.as_slice()),
                });
            }
        }
    }

    /// What the RAM around the target of the jump at `site` holds when a
    /// run from a reset entry first makes it ([`crate::conc::boot`]).
    fn boot_bytes(&self, site: Loc) -> Option<(u32, Vec<u8>)> {
        let boots: Vec<Loc> = self
            .env
            .boot
            .iter()
            .filter(|(_, o)| **o == Origin::Entry)
            .map(|(l, _)| *l)
            .collect();
        boots.into_iter().find_map(|from| {
            let cached = self.env.boots.borrow().get(&from).cloned();
            let run = cached.unwrap_or_else(|| {
                let r = Rc::new(crate::conc::boot(self.env, from, Mode::Sys));
                self.env.boots.borrow_mut().insert(from, r.clone());
                r
            });
            run.get(&(site.addr, site.thumb)).cloned()
        })
    }

    /// A call at `site` to a writer with a constant RAM destination in `r0`
    /// and a source loaded from a table of code addresses in `r1` (code
    /// copied to fast memory and run there), in the image or in a copy:
    /// each function of the table
    /// becomes a copy at the destination, of `r2` bytes when that is a
    /// constant that ends the copy in RAM, else
    /// up to the next function of the table or of the image (at most
    /// [`MAX_TABLE_COPY`]), and short of the functions other copies (not of
    /// a table) put in that RAM.
    fn table_copy(&mut self, site: Loc, st: &State) {
        let Some(dst) = st.reg(0).k32().filter(|d| self.env.image.is_ram(*d)) else {
            return;
        };
        let Abs::Tab(Rows {
            base, stride, n, ..
        }) = st.reg(1)
        else {
            return;
        };
        if !self.env.image.in_image(base) && self.env.image.copies_at(base).is_empty() {
            return;
        }
        let es = self.table_entries(base, stride, n, None);
        let mut starts: Vec<u32> = es.iter().map(|e| e.0).collect();
        starts.sort_unstable();
        starts.dedup();
        let known = st
            .reg(2)
            .k32()
            .filter(|&n| n > 0 && self.env.image.is_ram(dst.wrapping_add(n - 1)));
        for (addr, thumb) in es {
            let next_fn = self.env.stops.range(addr + 1..).next().copied();
            let gap = starts
                .iter()
                .copied()
                .find(|s| *s > addr)
                .into_iter()
                .chain(next_fn)
                .min()
                .map(|s| s - addr);
            let mut len =
                known.unwrap_or_else(|| gap.unwrap_or(MAX_TABLE_COPY).min(MAX_TABLE_COPY));
            if let Some(l) = self
                .env
                .entries
                .iter()
                .filter(|l| l.copy.is_some_and(|c| !self.env.image.is_table(c)))
                .filter(|l| l.addr > dst && l.addr - dst < len)
                .map(|l| l.addr - dst)
                .min()
            {
                len = l;
            }
            while len >= 4 && self.env.image.code_bytes(addr, len).is_none() {
                len -= 4;
            }
            let Some(bytes) = self
                .env
                .image
                .code_bytes(addr, len)
                .filter(|b| b.len() >= 4)
            else {
                continue;
            };
            self.out.copies.push(RamCopy {
                site,
                kind: CopyKind::Table(thumb),
                src: Some(addr),
                dst,
                bytes: Arc::from(bytes),
            });
        }
    }

    fn bounded_table_copy(&mut self, site: Loc, callee: Loc, st: &State) -> bool {
        let img = self.env.image;
        let Some(dst) = st
            .reg(0)
            .k32()
            .filter(|&a| img.is_ram(a) || img.is_copyable_image(a))
        else {
            return false;
        };
        let (
            Abs::Tab(src),
            Abs::Span {
                start,
                end,
                minus_one: false,
            },
        ) = (st.reg(1), st.reg(2))
        else {
            return false;
        };
        let Some(key) = src.key.filter(|_| start == src && end != src.base) else {
            return false;
        };
        if self.probe.is_some() || !img.in_image(src.base) || !img.in_image(end) {
            return false;
        }
        let length = st.reg(2);
        let mut check = site;
        let guard = (0..12).find_map(|_| {
            check = self.prev(check)?;
            let (reg, _) = self.compare(check)?;
            self.merged
                .get(&check)
                .filter(|state| state.reg(reg) == length)?;
            Some((check, reg))
        });
        let Some((check, reg)) = guard else {
            return false;
        };
        let len = src
            .n
            .min(MAX_TABLE)
            .min(src.base.abs_diff(end) / src.stride);
        for i in 0..len {
            if i & !u32::from(key.mask) != 0 {
                continue;
            }
            let offset = i * src.stride;
            let Some(a) = src.base.checked_add(offset) else {
                break;
            };
            let Some(b) = end.checked_add(offset) else {
                break;
            };
            let (Some(ptr), Some(top)) = (img.read(None, a, 4), img.read(None, b, 4)) else {
                break;
            };
            let Some(n) = top
                .checked_sub(ptr)
                .filter(|n| (4..=MAX_TABLE_COPY).contains(n))
            else {
                continue;
            };
            let addr = ptr & !1;
            let thumb = ptr & 1 != 0;
            if (!thumb && addr % 4 != 0)
                || !dst.checked_add(n - 1).is_some_and(|last| {
                    if img.is_ram(dst) {
                        img.is_ram(last)
                    } else {
                        img.is_copyable_image(last)
                    }
                })
            {
                continue;
            }
            if !self
                .walk_to(check, site, reg, n)
                .ok()
                .flatten()
                .is_some_and(|args| {
                    args.reg(0).k32() == Some(dst)
                        && args.reg(1) == Abs::Tab(src)
                        && args.reg(2).k32() == Some(n)
                })
            {
                continue;
            }
            let Some(bytes) = img.rom_bytes(addr, n) else {
                continue;
            };
            let mut args = [Abs::Top; 13];
            args[..3].copy_from_slice(&[dst, ptr, n].map(|x| Abs::K(u128::from(x))));
            let Some(result) = self.written(callee, args, true) else {
                continue;
            };
            if !result.ranges.iter().any(|(at, b)| *at == dst && b == bytes) {
                continue;
            }
            self.out.copies.push(RamCopy {
                site,
                kind: CopyKind::Table(thumb),
                src: Some(addr),
                dst,
                bytes: Arc::from(bytes),
            });
        }
        true
    }

    /// A jump from the image at `site` into RAM that copies already hold:
    /// when the boot leaves other bytes at `addr` by the time it makes the
    /// jump (a boot that stores two instructions over code it copied
    /// before and runs them), those bytes become a copy too.
    fn boot_rewrite(&mut self, site: Loc, addr: u32, copies: &[Loc]) {
        if self.env.depth > 0 || site.copy.is_some() || !self.env.image.is_ram(addr) {
            return;
        }
        let Some((dst, bytes)) = self.boot_bytes(site) else {
            return;
        };
        let off = addr.wrapping_sub(dst) as usize;
        let Some(want) = bytes.get(off..off + 4) else {
            return;
        };
        let held = copies.iter().any(|l| {
            l.copy.is_some_and(|c| {
                self.env
                    .image
                    .read(Some(c), addr, 4)
                    .is_some_and(|w| w.to_le_bytes() == want)
            })
        });
        if !held {
            self.out.copies.push(RamCopy {
                site,
                kind: CopyKind::Run,
                src: None,
                dst,
                bytes: Arc::from(bytes.as_slice()),
            });
        }
    }

    fn targets(&mut self, at: Loc, addr: u32, thumb: bool) -> Vec<Loc> {
        match locs(self.env.image, at, addr, thumb) {
            Ok(v) => {
                self.boot_rewrite(at, addr, &v);
                v
            }
            Err(k) => {
                if k == UnresolvedKind::RamNoCopy {
                    self.out.outside.push(Loc::rom(addr, thumb));
                    self.inline_copy(at, addr);
                }
                self.unresolved(at, k, format!("{addr:#010x}"));
                Vec::new()
            }
        }
    }

    /// Continues after a call from `site` to a function with summary `s`.
    fn resume(&mut self, site: Loc, st: &State, s: Summary) {
        if !s.returns {
            return;
        }
        let mut after = st.clone();
        if self.env.image.options.reachable_locals {
            after.forget_reachable_locals();
        }
        after.clobber(s.keep, s.psr);
        let mut t = after.regs.clone();
        t[relift_cpu_arm32::regs::T.index()] = Abs::K(u128::from(site.thumb));
        after.regs = t;
        let fall = self.fall_loc(site);
        self.succ(site, fall, after);
    }

    fn call(&mut self, site: Loc, t: Abs, st: &State, kind: EdgeKind) {
        let Abs::K(v) = t else {
            self.call_dynamic(site, t, st);
            return;
        };
        let Some(thumb) = st.thumb() else {
            self.unresolved(
                site,
                UnresolvedKind::UnknownState,
                format!("call to {v:#010x}"),
            );
            return;
        };
        let mut s = Summary::new(false, 0x7FFF);
        let callees = self.targets(site, v as u32, thumb);
        if callees.is_empty() {
            // A callee the run cannot reach is not proof that the call
            // never returns.
            s = if self.env.image.platform.external(v as u32) {
                Summary::new(true, AAPCS_KEEP)
            } else {
                Summary::opaque()
            };
        }
        if let Some(p) = self.probe
            && callees.iter().any(|c| !self.callee_passes(p, *c))
        {
            self.reject();
            return;
        }
        for callee in callees {
            self.out.edges.push(Edge {
                site,
                target: callee,
                kind,
            });
            self.out.edge_psr.push(st.psr());
            let ran = self.constant_call(site, callee, st);
            let cs = self.env.summary(callee);
            if cs.writes && !self.bounded_table_copy(site, callee, st) {
                self.table_copy(site, st);
            }
            self.out.writes |= cs.writes;
            let addr = |a: Abs| {
                is_param(a)
                    || a.k32()
                        .is_some_and(|k| self.env.image.is_ram(k) || self.env.image.is_source(k))
            };
            if (cs.writes || cs.spec)
                && (0..4).any(|r| is_param(st.reg(r)))
                && (0..4).filter(|r| addr(st.reg(*r))).count() >= 2
            {
                self.out.spec = true;
            }
            if cs.spec && !ran {
                self.special(callee, st);
            }
            if cs.ret_lr && kind == EdgeKind::Call && self.case_call(site, callee, st) {
                continue;
            }
            let effects = cs.effects.clone();
            self.apply(site, &effects, st);
            if let Some(o) = cs.frame_exit {
                self.frame_exit(site, o, st);
            }
            let cs = match cs.via {
                Some((r, bx)) => self.via(site, callee, r, bx, st, cs),
                None => cs,
            };
            s.returns |= cs.returns;
            s.keep &= cs.keep;
            s.psr &= cs.psr;
        }
        self.resume(site, st, s);
    }

    /// The code addresses in the table at `base` with `stride`: the first
    /// `n` entries at most, from the first while each is a code address
    /// (zero entries are skipped), with the state from bit 0 when `thumb`
    /// is `None`. A ROM table also ends before the next stop (the base of
    /// another table, an address discovered code both takes as a constant
    /// and reads as a table, or a function entry). The ROM words read are
    /// data.
    fn table_entries(
        &mut self,
        base: u32,
        stride: u32,
        n: u32,
        thumb: Option<bool>,
    ) -> Vec<(u32, bool)> {
        let mut out = Vec::new();
        let ram = self.env.image.is_ram(base);
        let cut = if ram {
            u32::MAX
        } else {
            self.env
                .stops
                .range(base.saturating_add(1)..)
                .next()
                .copied()
                .unwrap_or(u32::MAX)
        };
        let mut end = base;
        for i in 0..MAX_TABLE.min(n) {
            let a = base.wrapping_add(i * stride);
            if !ram {
                end = a.saturating_add(4);
            }
            if a.checked_add(4).is_none_or(|e| e > cut) {
                break;
            }
            let mut vals: Vec<u32> = Vec::new();
            if ram {
                self.out.reads.insert(a);
                for c in self.env.image.copies_at(a) {
                    if let Some(v) = self.env.image.read(Some(c), a, 4) {
                        vals.push(v);
                    }
                }
                if let Some(p) = self.env.ptrs.get(&a) {
                    vals.extend(p.iter().copied());
                }
            } else if let Some(v) = self.env.image.read(None, a, 4) {
                vals.push(v);
            }
            if vals.is_empty() {
                break;
            }
            let mut ok = true;
            let mut here = Vec::new();
            for v in vals {
                if v == 0 {
                    continue;
                }
                let th = thumb.unwrap_or(v & 1 == 1);
                let addr = if th { v & !1 } else { v };
                let rom = self.env.image.platform.code_addr(addr);
                let in_ram =
                    self.env.image.is_ram(addr) && !self.env.image.copies_at(addr).is_empty();
                if addr % 4 != 0 && !th || !(rom || in_ram) {
                    ok = false;
                    break;
                }
                here.push((addr, th));
            }
            if !ok {
                break;
            }
            if !ram {
                self.out.data.push((a, 4));
            }
            out.extend(here);
        }
        if !ram {
            self.out.tab_reads.push((base, end));
        }
        out.sort_unstable();
        out.dedup();
        out
    }

    /// A transfer to a word of the ROM table at `base`.
    fn tab_transfer(
        &mut self,
        site: Loc,
        (base, stride, n): (u32, u32, u32),
        thumb: Option<bool>,
        st: &State,
        linked: bool,
    ) -> Summary {
        let es = self.table_entries(base, stride, n, thumb);
        if es.is_empty() {
            self.unresolved(
                site,
                UnresolvedKind::IndirectJump,
                format!("table {base:#010x} has no code address"),
            );
            if linked {
                self.resume(site, st, Summary::opaque());
            }
            return Summary::opaque();
        }
        let mut s = Summary::new(false, 0x7FFF);
        let mut reached = false;
        for (addr, th) in es {
            for t in self.targets(site, addr, th) {
                reached = true;
                self.out.edges.push(Edge {
                    site,
                    target: t,
                    kind: EdgeKind::Pointer,
                });
                self.out.edge_psr.push(st.psr());
                let ts = self.env.summary(t);
                s.returns |= ts.returns;
                s.keep &= ts.keep;
                s.psr &= ts.psr;
            }
        }
        if !reached {
            s = Summary::opaque();
        }
        if linked {
            self.resume(site, st, s.clone());
        }
        s
    }

    /// A call to a function that leaves through the word at offset `o`
    /// of its entry stack: that word is in this function's frame.
    fn frame_exit(&mut self, site: Loc, o: i32, st: &State) {
        let Some(p) = st.reg(SP).stack_off() else {
            self.unresolved(
                site,
                UnresolvedKind::IndirectJump,
                "epilogue with unknown stack".to_owned(),
            );
            return;
        };
        let slot = p + o;
        let v = match st.stack.get(&slot) {
            Some(v) => *v,
            None if slot >= 0 && !st.frame_dirty.contains(&slot) => Abs::sym(Base::Frame(slot), 0),
            None => Abs::Top,
        };
        let mut after = st.clone();
        after.clobber(0, false);
        match v {
            Abs::S(Sym {
                base: Base::Entry(LR),
                off: 0,
                ..
            }) => self.rets.push(after),
            Abs::S(Sym {
                base: Base::Frame(q),
                off: 0,
                ..
            }) => {
                let own = self.out.summary.get_or_insert(Summary::new(false, 0x7FFF));
                own.frame_exit.get_or_insert(q);
            }
            _ => self.unresolved(
                site,
                UnresolvedKind::IndirectJump,
                "epilogue target not known".to_owned(),
            ),
        }
    }

    /// A jump from `site` to the entry of another function `to`: that
    /// function returns to this function's caller, so its effects, its
    /// returns and the registers it keeps are this function's from here.
    fn tail(&mut self, site: Loc, to: Loc, st: &State) {
        self.out.edges.push(Edge {
            site,
            target: to,
            kind: EdgeKind::Tail,
        });
        self.out.edge_psr.push(st.psr());
        let cs = self.env.summary(to);
        let effects = cs.effects.clone();
        self.apply(site, &effects, st);
        if let Some(o) = cs.frame_exit {
            self.frame_exit(site, o, st);
        }
        let cs = match cs.via {
            Some((r, bx)) => self.via(site, to, r, bx, st, cs),
            None => cs,
        };
        if cs.returns {
            let mut after = st.clone();
            after.clobber(cs.keep, cs.psr);
            self.rets.push(after);
        }
    }

    /// A call whose registers name both a ROM and a RAM address is run
    /// with the constants in `r0`-`r12`; what it writes to RAM becomes
    /// copies.
    fn constant_call(&mut self, site: Loc, callee: Loc, st: &State) -> bool {
        if self.probe.is_some() {
            return false;
        }
        let args: Args = std::array::from_fn(|i| st.reg(i as u8));
        let ks: Vec<u32> = args.iter().filter_map(|a| a.k32()).collect();
        let ram: BTreeSet<u32> = ks
            .iter()
            .copied()
            .filter(|a| self.env.image.is_ram(*a))
            .collect();
        let image = ks.iter().any(|a| self.env.image.is_source(*a));
        if !(self.env.image.options.image_calls && image)
            && (ram.is_empty() || !(image || ram.len() > 1))
        {
            return false;
        }
        let Some(w) = self.written(callee, args, false) else {
            return true;
        };
        for (dst, bytes) in &w.ranges {
            if bytes.len() >= 4 {
                self.out.copies.push(RamCopy {
                    site,
                    kind: CopyKind::Run,
                    src: None,
                    dst: *dst,
                    bytes: Arc::from(bytes.as_slice()),
                });
            }
        }
        self.out.moves.extend(w.moves.iter().copied());
        true
    }

    fn written(&self, callee: Loc, args: Args, proof: bool) -> Option<Rc<crate::conc::Written>> {
        let key = (callee, args, proof);
        let cached = self.env.runs.borrow().get(&key).cloned();
        cached.unwrap_or_else(|| {
            let got = crate::conc::run_call(self.env, callee, args, proof).map(Rc::new);
            self.env.runs.borrow_mut().insert(key, got.clone());
            got
        })
    }

    /// A call that passes constants to a function that passes its
    /// arguments on to a writer: the callee is run again with them, and
    /// the copies and constant stores that run finds are this run's.
    fn special(&mut self, callee: Loc, st: &State) {
        if self.probe.is_some()
            || self.env.depth >= MAX_SPEC_DEPTH
            || !(0..13u8).any(|r| {
                st.reg(r)
                    .k32()
                    .is_some_and(|a| self.env.image.is_ram(a) || self.env.image.is_source(a))
            })
        {
            return;
        }
        let args: Args = std::array::from_fn(|i| match st.reg(i as u8) {
            a @ Abs::K(_) => a,
            _ => Abs::Top,
        });
        let key = (callee, args);
        let cached = self
            .env
            .specials
            .borrow()
            .get(&key)
            .map(|s| s.special.clone());
        let sp = match cached {
            Some(sp) => sp,
            None => {
                let psr = st.psr();
                let depth = self.env.depth + 1;
                let (sp, deps) = run_special(self.env, key, &psr, depth, self.no_tables);
                let sp = Rc::new(sp);
                self.env.specials.borrow_mut().insert(
                    key,
                    SpecialRun {
                        special: sp.clone(),
                        deps,
                        psr,
                        depth,
                        stale: false,
                    },
                );
                sp
            }
        };
        if !self.out.specials_used.contains(&key) {
            self.out.specials_used.push(key);
        }
        self.out.copies.extend(sp.copies.iter().cloned());
        self.out.ptr_stores.extend(sp.ptr_stores.iter().copied());
        self.out.ptr_open.extend(sp.ptr_open.iter().copied());
        self.out.moves.extend(sp.moves.iter().copied());
        self.out.irq.extend(sp.irq.iter().copied());
    }

    /// A call to `callee`, which jumps to the address in entry register
    /// `r`: the call reaches that address. The summary of the pair.
    fn via(&mut self, site: Loc, callee: Loc, r: u8, bx: bool, st: &State, cs: Summary) -> Summary {
        let v = st.reg(r);
        match v {
            Abs::K(x) => {
                let x = x as u32;
                let thumb = if bx { x & 1 == 1 } else { site.thumb };
                let addr = if thumb { x & !1 } else { x & !3 };
                let mut s = Summary::new(cs.returns, cs.keep);
                s.psr = cs.psr;
                let ts = self.targets(site, addr, thumb);
                if ts.is_empty() {
                    return Summary::opaque();
                }
                for t in ts {
                    self.out.edges.push(Edge {
                        site,
                        target: t,
                        kind: EdgeKind::Via,
                    });
                    self.out.edge_psr.push(st.psr());
                    let ts = self.env.summary(t);
                    s.returns |= ts.returns;
                    s.keep &= ts.keep;
                    s.psr &= ts.psr;
                }
                s
            }
            Abs::S(Sym {
                base: Base::Entry(k),
                off: 0,
                ..
            }) => {
                let own = self.out.summary.get_or_insert(Summary::new(false, 0x7FFF));
                own.via.get_or_insert((k, bx));
                Summary::new(false, 0x7FFF)
            }
            Abs::S(Sym {
                base: Base::Mem(a),
                off: 0,
                ..
            }) => self.pointer(site, a, (!bx).then_some(site.thumb), st, false),
            Abs::Tab(Rows {
                base, stride, n, ..
            }) => self.tab_transfer(
                site,
                (base, stride, n),
                (!bx).then_some(site.thumb),
                st,
                false,
            ),
            _ => {
                self.unresolved(
                    site,
                    UnresolvedKind::IndirectCall,
                    format!("r{r} passed to {callee} not constant"),
                );
                Summary::opaque()
            }
        }
    }

    fn call_dynamic(&mut self, site: Loc, t: Abs, st: &State) {
        if let Abs::S(Sym {
            base: Base::Mem(a),
            off: 0,
            ..
        }) = t
        {
            let thumb = st.thumb();
            self.pointer(site, a, thumb, st, true);
            return;
        }
        self.unresolved(
            site,
            UnresolvedKind::IndirectCall,
            "target not constant".to_owned(),
        );
        self.resume(site, st, Summary::opaque());
    }

    /// A transfer through the RAM word at `a`, or the image variable at
    /// `a` ([`Image::variable`]): to every constant discovered code stores
    /// there and the variable's first value, but zero (a null pointer,
    /// which a program tests before it calls). When code also stores a
    /// value that is not constant there, the transfer can reach code the
    /// analysis does not see, and its summary is the opaque one. `thumb` is the target
    /// state, `None` when the transfer interworks.
    fn pointer(
        &mut self,
        site: Loc,
        a: u32,
        thumb: Option<bool>,
        st: &State,
        linked: bool,
    ) -> Summary {
        self.out.reads.insert(a);
        let first = (self.env.image.kind(a) == Kind::Image)
            .then(|| self.env.image.read(None, a, 4))
            .flatten();
        let mut vals: Vec<u32> = self
            .env
            .ptrs
            .get(&a)
            .into_iter()
            .flatten()
            .copied()
            .chain(first)
            .filter(|v| *v != 0)
            .collect();
        vals.sort_unstable();
        vals.dedup();
        if vals.is_empty() {
            self.unresolved(site, UnresolvedKind::PointerNoStore, format!("[{a:#010x}]"));
            if linked {
                self.resume(site, st, Summary::opaque());
            }
            return Summary::opaque();
        }
        let mut s = Summary::new(false, 0x7FFF);
        let mut reached = false;
        for v in vals {
            let th = thumb.unwrap_or(v & 1 == 1);
            let addr = if th { v & !1 } else { v & !3 };
            for t in self.targets(site, addr, th) {
                reached = true;
                self.out.edges.push(Edge {
                    site,
                    target: t,
                    kind: EdgeKind::Pointer,
                });
                self.out.edge_psr.push(st.psr());
                let ts = self.env.summary(t);
                s.returns |= ts.returns;
                s.keep &= ts.keep;
                s.psr &= ts.psr;
            }
        }
        if !reached || self.env.open.contains(&a) {
            s = Summary::opaque();
        }
        if linked {
            self.resume(site, st, s.clone());
        }
        s
    }

    /// A transfer from `site` to `t`; `computed` when the instruction's
    /// target is a register or a load (`enc`'s exit is dynamic): a constant
    /// target is then also a function entry of its own, as the lifted code
    /// reaches it through dispatch (a veneer's `LDR R12, [PC]; BX R12`),
    /// while this run goes on there with what it knows (a boot that jumps
    /// to code it copied).
    fn jump(
        &mut self,
        site: Loc,
        (enc, computed): (Encoding, bool),
        bx: bool,
        t: Abs,
        out: &Out,
        link: bool,
    ) {
        let st = &out.st;
        if !link && !plain_return(&t) && self.jumps_through_lr(site) {
            let own = self.out.summary.get_or_insert(Summary::new(false, 0x7FFF));
            own.ret_lr = true;
        }
        if link && !matches!(t, Abs::K(v) if v as u32 == self.fall_loc(site).addr) {
            self.out.linked.insert(site);
        }
        if !link
            && matches!(t, Abs::Tab(_) | Abs::Top | Abs::B { .. })
            && !self.no_tables.contains(&site)
            && self.table(site, out)
        {
            return;
        }
        match t {
            Abs::K(v) => {
                let v = v as u32;
                let Some(thumb) = st.thumb() else {
                    self.unresolved(
                        site,
                        UnresolvedKind::UnknownState,
                        format!("jump to {v:#010x}"),
                    );
                    return;
                };
                let fall = self.fall_loc(site);
                if v == fall.addr && thumb == site.thumb {
                    self.succ(site, fall, st.clone());
                    return;
                }
                if link {
                    self.call(site, t, st, EdgeKind::LinkedJump);
                    return;
                }
                let image = self.env.image;
                if v < self.entry.addr
                    && let Some(copy) = self.entry.copy
                    && image.is_table(copy)
                    && image.holds(copy, v)
                {
                    let entry_word = image.fetch(self.entry);
                    for id in image.copies_at(v) {
                        let copy = Some(id);
                        let other = image.fetch(Loc { copy, ..self.entry });
                        if other.is_none() || other == entry_word {
                            let target = Loc {
                                copy,
                                ..Loc::rom(v, thumb)
                            };
                            self.tail(site, target, st);
                        }
                    }
                    return;
                }
                let tos = self.targets(site, v, thumb);
                if tos.is_empty() {
                    // A jump to code the run cannot reach (another unit's
                    // RAM) leaves for a function that returns to the caller.
                    let cs = if self.env.image.platform.external(v) {
                        Summary::new(true, AAPCS_KEEP)
                    } else {
                        Summary::opaque()
                    };
                    let mut after = st.clone();
                    after.clobber(cs.keep, cs.psr);
                    self.rets.push(after);
                }
                for to in tos {
                    if computed && to != self.entry && !self.env.entries.contains(&to) {
                        self.out.edges.push(Edge {
                            site,
                            target: to,
                            kind: EdgeKind::Tail,
                        });
                        self.out.edge_psr.push(st.psr());
                        self.succ(site, to, st.clone());
                    } else if to != self.entry && self.env.entries.contains(&to) {
                        self.tail(site, to, st);
                    } else {
                        self.succ(site, to, st.clone());
                    }
                }
            }
            Abs::S(Sym {
                base: Base::Entry(LR),
                off: 0,
                ..
            }) if !link => self.rets.push(st.clone()),
            Abs::S(Sym {
                base: Base::Frame(o),
                off: 0,
                ..
            }) if !link => {
                let own = self.out.summary.get_or_insert(Summary::new(false, 0x7FFF));
                own.frame_exit.get_or_insert(o);
            }
            Abs::S(Sym {
                base: Base::Entry(r),
                off: 0,
                ..
            }) if !link => {
                let own = self.out.summary.get_or_insert(Summary::new(false, 0x7FFF));
                own.via.get_or_insert((r, bx));
            }
            Abs::Tab(Rows {
                base, stride, n, ..
            }) if link => {
                let thumb = if bx { None } else { Some(site.thumb) };
                self.tab_transfer(site, (base, stride, n), thumb, st, link);
            }
            Abs::Tab(Rows {
                base, stride, n, ..
            }) => {
                let thumb = if bx { None } else { Some(site.thumb) };
                let es = self.table_entries(base, stride, n, thumb);
                if es.is_empty() {
                    self.unresolved(
                        site,
                        UnresolvedKind::IndirectJump,
                        format!("table {base:#010x} has no code address"),
                    );
                }
                for (addr, th) in es {
                    for to in self.targets(site, addr, th) {
                        let mut s2 = st.clone();
                        s2.regs[regs::T.index()] = Abs::K(u128::from(th));
                        if to != self.entry && self.env.entries.contains(&to) {
                            self.tail(site, to, &s2);
                        } else {
                            self.succ(site, to, s2);
                        }
                    }
                }
            }
            Abs::S(Sym {
                base: Base::Mem(a),
                off: 0,
                ..
            }) => {
                let thumb = if bx { None } else { st.thumb() };
                if thumb.is_none() && !bx {
                    self.unresolved(site, UnresolvedKind::UnknownState, format!("[{a:#010x}]"));
                    return;
                }
                self.pointer(site, a, thumb, st, link);
            }
            _ if !link && self.env.image.options.switches && self.unbounded_index(site, st) => {}
            _ => {
                let detail = format!("{} target not constant", enc.name());
                if link {
                    self.unresolved(site, UnresolvedKind::IndirectCall, detail);
                    self.resume(site, st, Summary::opaque());
                } else {
                    self.unresolved(site, UnresolvedKind::IndirectJump, detail);
                }
            }
        }
    }

    /// Whether the instruction at `l` is `BX LR` or `MOV PC, LR`.
    fn jumps_through_lr(&self, l: Loc) -> bool {
        let Some(w) = self.env.image.fetch(l) else {
            return false;
        };
        if l.thumb {
            w == 0x4770 || w == 0x46F7
        } else {
            w & 0x0FFF_FFFF == 0x012F_FF1E || w & 0x0FFF_FFFF == 0x01A0_F00E
        }
    }

    /// A call at `site` to `callee`, which returns through an address it
    /// computes from its return address, under a compare that bounds an
    /// index: the callee runs with the caller's constants for every index
    /// that reaches the call, and where it returns to goes on from the
    /// call. `false` when there is no such bound or a run fails.
    fn case_call(&mut self, site: Loc, callee: Loc, st: &State) -> bool {
        let Some((cmp_at, r, max)) = self.bound(site) else {
            return false;
        };
        let mut to = BTreeSet::new();
        for i in 0..=max {
            let Ok(at) = self.walk_to(cmp_at, site, r, i) else {
                return false;
            };
            let Some(at) = at else { continue };
            let args: Args = std::array::from_fn(|k| match at.reg(k as u8) {
                a @ Abs::K(_) => a,
                _ => Abs::Top,
            });
            let Some(t) = crate::conc::run_return(self.env, site, callee, args) else {
                return false;
            };
            // A callee that only ends in a conditional `BX LR` is no
            // computed return: where it goes on lies past the call and
            // within reach of the caller's own code.
            let past = t.addr.wrapping_sub(self.fall_loc(site).addr);
            if t.copy != site.copy || past > MAX_RETURN_SKIP {
                return false;
            }
            to.insert(t);
        }
        if to.is_empty() {
            return false;
        }
        for t in to {
            for l in self.targets(site, t.addr, t.thumb) {
                let mut s = st.clone();
                s.regs[regs::T.index()] = Abs::K(u128::from(t.thumb));
                self.succ(site, l, s);
            }
        }
        true
    }

    /// The compare that bounds an index before `site`: where it is, its
    /// register and the largest index that passes the conditional
    /// instruction after it.
    fn bound(&self, site: Loc) -> Option<(Loc, u8, u32)> {
        let mut check = None;
        let mut l = site;
        for _ in 0..12u32 {
            if !self.merged.contains_key(&l) {
                break;
            }
            if let Some(c) = self.condition(l) {
                check = Some((l, c));
                break;
            }
            l = self.prev(l)?;
        }
        let (cond_at, cond) = check?;
        if !matches!(cond, 0 | 1 | 2 | 3 | 8 | 9) {
            return None;
        }
        let mut cmp_at = self.prev(cond_at)?;
        let mut cmp = self.compare(cmp_at);
        if self.env.image.options.switches {
            for _ in 0..MAX_COMPARE_GAP {
                if cmp.is_some() || !self.merged.contains_key(&cmp_at) || !self.passes_flags(cmp_at)
                {
                    break;
                }
                cmp_at = self.prev(cmp_at)?;
                cmp = self.compare(cmp_at);
            }
        }
        let (r, max) = cmp?;
        (max <= 1024 && self.merged.contains_key(&cmp_at)).then_some((cmp_at, r, max))
    }

    /// Runs the code from `from` with register `r` = `i` to `site`: the
    /// state there, `Ok(None)` when it leaves `from..=site` first.
    fn walk_to(&self, from: Loc, site: Loc, r: u8, i: u32) -> Result<Option<State>, ()> {
        let mut st = self.merged.get(&from).ok_or(())?.clone();
        st.regs[usize::from(r)] = Abs::K(u128::from(i));
        let mut l = from;
        for _ in 0..32 {
            if l == site {
                return Ok(Some(st));
            }
            let w = self.env.image.fetch(l).ok_or(())?;
            let lifted = self.env.lift(l, w).map_err(|_| ())?;
            let out = eval::eval(&lifted.1, l, &st, self.env.image, true, None);
            if out.may_skip && out.may_run {
                return Err(());
            }
            let next = if out.may_run {
                let [Abs::K(t)] = out.targets[..] else {
                    return Err(());
                };
                st = out.st;
                Loc {
                    addr: t as u32,
                    thumb: st.thumb().ok_or(())?,
                    copy: l.copy,
                }
            } else {
                self.fall_loc(l)
            };
            if next.thumb != l.thumb || next.addr < from.addr || next.addr > site.addr {
                return Ok(None);
            }
            l = next;
        }
        Err(())
    }

    /// The index and constant bound of a compare at `l`.
    fn compare(&self, l: Loc) -> Option<(u8, u32)> {
        let w = self.env.image.fetch(l)?;
        let (enc, _) = &*self.lift(l, w).ok()?;
        match enc {
            Encoding::CMP_i_T1 => Some((((w >> 8) & 7) as u8, w & 0xFF)),
            Encoding::CMP_r_T1 => Some((
                (w & 7) as u8,
                self.merged.get(&l)?.reg(((w >> 3) & 7) as u8).k32()?,
            )),
            Encoding::CMP_i_T2 => {
                let imm12 = (w >> 10 & 1) << 11 | (w >> 28 & 7) << 8 | (w >> 16 & 0xFF);
                Some(((w & 0xF) as u8, thumb_expand_imm(imm12)?))
            }
            Encoding::CMP_i_A1 if w >> 28 == 0xE => {
                let rot = (w >> 8) & 0xF;
                Some((((w >> 16) & 0xF) as u8, (w & 0xFF).rotate_right(2 * rot)))
            }
            // An ARM switch may hoist the limit into a register. Only
            // accept an unconditional CMP with an unshifted operand.
            Encoding::CMP_r_A1
                if self.env.image.options.switches && w >> 28 == 0xE && w & 0xFF0 == 0 =>
            {
                let rn = ((w >> 16) & 0xF) as u8;
                let rm = (w & 0xF) as u8;
                if rn == rm || rn == 15 || rm == 15 {
                    return None;
                }
                let Abs::K(max) = self.merged.get(&l)?.regs[usize::from(rm)] else {
                    return None;
                };
                Some((rn, u32::try_from(max).ok()?))
            }
            _ => None,
        }
    }

    /// Whether the instruction at `l` leaves the flags as they are and goes
    /// on to the next one.
    fn passes_flags(&self, l: Loc) -> bool {
        let Some(w) = self.env.image.fetch(l) else {
            return false;
        };
        let Ok(lifted) = self.lift(l, w) else {
            return false;
        };
        let b = &lifted.1;
        b.exit.flow == Flow::Jump
            && b.exit.next == Next::Const(u64::from(self.fall_loc(l).addr))
            && !b
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::Set(r, _) if FLAG_REGS.contains(&r)))
    }

    /// The jump at `site` as an index into the code right after the address
    /// it reads as the program counter: that address and how far the
    /// target moves per index, when the target is that address plus or
    /// minus an index the run does not bound (`add pc, pc, rX, lsl #n`, or
    /// `sub pc, pc, rX` with a negative index, an unrolled loop's tail) and
    /// reads no memory.
    fn index_jump(&self, site: Loc) -> Option<(u32, u32)> {
        let w = self.env.image.fetch(site)?;
        let lifted = self.lift(site, w).ok()?;
        let at = |k: u32| {
            let mut st = State::entry(site.thumb);
            for r in &mut st.regs[..15] {
                *r = Abs::K(u128::from(k));
            }
            let out = eval::eval(&lifted.1, site, &st, self.env.image, false, None);
            match (out.targets.first(), out.data.is_empty() && !out.ptr_load) {
                (Some(Abs::K(t)), true) => u32::try_from(*t).ok(),
                _ => None,
            }
        };
        let base = site.addr.wrapping_add(2 * site.size());
        let (t0, t1) = (at(0)?, at(2)?);
        (t0 == base && t1 != t0).then_some((base, t1.abs_diff(t0) / 2))
    }

    /// An instruction at `l` that always branches to a constant address
    /// within the function (`B`).
    fn is_branch(&self, l: Loc) -> bool {
        let Some(w) = self.env.image.fetch(l) else {
            return false;
        };
        let Ok(lifted) = self.lift(l, w) else {
            return false;
        };
        let b = &lifted.1;
        let guarded = b
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Guard(_, COND_FAIL)));
        !guarded
            && b.exit.flow == Flow::Jump
            && matches!(b.exit.next, Next::Const(t) if t != u64::from(self.fall_loc(l).addr))
    }

    /// A jump into the code after it by an index with no bound: every
    /// branch of a table of them there, or else every instruction of the
    /// code there up to the first that does not go on to the next (an
    /// unrolled loop entered part way). Either is the jump's table.
    fn unbounded_index(&mut self, site: Loc, st: &State) -> bool {
        let Some((base, _)) = self.index_jump(site) else {
            return false;
        };
        let at = |n: u32| Loc {
            addr: base.wrapping_add(n * site.size()),
            ..site
        };
        let mut targets: Vec<Loc> = (0..MAX_TABLE)
            .map(at)
            .take_while(|&l| self.is_branch(l))
            .collect();
        if targets.is_empty() {
            for n in 0..MAX_TABLE {
                let l = at(n);
                targets.push(l);
                if !self.falls_through(l) {
                    break;
                }
            }
        }
        for &l in &targets {
            self.succ(site, l, st.clone());
        }
        self.out.tables.push(Table {
            site,
            check: site,
            max: targets.len() as u32 - 1,
            targets,
        });
        true
    }

    /// Whether the instruction at `l` lifts and always goes on to the next
    /// one (conditional or not), so unrolled code may be entered after it.
    fn falls_through(&self, l: Loc) -> bool {
        let Some(w) = self.env.image.fetch(l) else {
            return false;
        };
        let Ok(lifted) = self.lift(l, w) else {
            return false;
        };
        let b = &lifted.1;
        b.exit.flow == Flow::Jump && b.exit.next == Next::Const(u64::from(self.fall_loc(l).addr))
    }

    /// The condition field of a conditional instruction at `l`.
    fn condition(&self, l: Loc) -> Option<u32> {
        let w = self.env.image.fetch(l)?;
        let (enc, _) = &*self.lift(l, w).ok()?;
        let c = match enc {
            Encoding::B_T1 => (w >> 8) & 0xF,
            Encoding::B_T3 | Encoding::B_T3_ => (w >> 6) & 0xF,
            _ if !l.thumb => w >> 28,
            _ => return None,
        };
        (c < 0xE).then_some(c)
    }

    /// Runs the code from `from` with register `r` = `i` until it leaves
    /// `from..=site` (`Ok(None)`) or takes the jump at `site`. Loads from
    /// the image read its bytes even when the image is writable: a switch's
    /// table of offsets resolves the jump (the compiler's halfword tables
    /// read with LDRSH).
    fn walk(
        &self,
        from: Loc,
        site: Loc,
        r: u8,
        i: u32,
        data: &mut Vec<(u32, u8)>,
    ) -> Result<Option<(u32, bool)>, ()> {
        let mut st = self.merged.get(&from).ok_or(())?.clone();
        st.regs[usize::from(r)] = Abs::K(u128::from(i));
        let mut l = from;
        for _ in 0..32 {
            let w = self.env.image.fetch(l).ok_or(())?;
            let lifted = self.lift(l, w).map_err(|_| ())?;
            let out = eval::eval(&lifted.1, l, &st, self.env.image, true, None);
            if out.may_skip && out.may_run {
                return Err(());
            }
            data.extend(out.data.iter().copied());
            let next = if out.may_run {
                let [Abs::K(t)] = out.targets[..] else {
                    // A guard may return directly (POPHI into PC). Both
                    // alignments of the saved LR leave the switch.
                    if l != site && !out.targets.is_empty() && out.targets.iter().all(plain_return)
                    {
                        return Ok(None);
                    }
                    return Err(());
                };
                st = out.st;
                let thumb = st.thumb().ok_or(())?;
                if l == site {
                    return Ok(Some((t as u32, thumb)));
                }
                Loc {
                    addr: t as u32,
                    thumb,
                    copy: l.copy,
                }
            } else {
                if l == site {
                    return Ok(None);
                }
                self.fall_loc(l)
            };
            if next.thumb != l.thumb || next.addr < from.addr || next.addr > site.addr {
                return Ok(None);
            }
            l = next;
        }
        Err(())
    }

    fn signed_range(&self, bmi: Loc) -> Option<(Loc, u32)> {
        if bmi.thumb || !self.env.image.options.switches {
            return None;
        }
        let before = |n| {
            Some(Loc {
                addr: bmi.addr.checked_sub(n)?,
                ..bmi
            })
        };
        let cmp = before(12)?;
        let bgt = before(8)?;
        let sub = before(4)?;
        let w = self.env.image.fetch(sub)?;
        if self.env.image.fetch(bmi)? >> 24 != 0x4A
            || self.env.image.fetch(bgt)? >> 24 != 0xCA
            || w >> 20 != 0xE25
            || (w >> 12) & 15 == 15
            || !self.merged.contains_key(&sub)
            || !self.merged.contains_key(&bgt)
        {
            return None;
        }
        let (r, max) = self.compare(cmp)?;
        let min = (w & 255).rotate_right(2 * ((w >> 8) & 15));
        (r != 15 && u32::from(r) == (w >> 16) & 15 && min <= max).then_some((cmp, min))
    }

    /// Enumerate the cases reaching a computed jump under a constant bound.
    fn table(&mut self, site: Loc, out: &Out) -> bool {
        let mut check = None;
        let mut at = Some(site);
        for _ in 0..12u32 {
            let Some(l) = at else {
                break;
            };
            if !self.merged.contains_key(&l) {
                break;
            }
            if let Some(c) = self.condition(l) {
                check = Some((l, c));
                break;
            }
            at = self.prev(l);
        }
        let Some((cond_at, cond)) = check else {
            return false;
        };
        let (mut cmp_at, min) = match cond {
            4 => {
                let Some(range) = self.signed_range(cond_at) else {
                    return false;
                };
                range
            }
            0 | 1 | 2 | 3 | 8 | 9 => {
                let Some(l) = self.prev(cond_at) else {
                    return false;
                };
                (l, 0)
            }
            _ => return false,
        };
        let mut cmp = self.compare(cmp_at);
        if self.env.image.options.switches {
            for _ in 0..MAX_COMPARE_GAP {
                if cmp.is_some() || !self.merged.contains_key(&cmp_at) || !self.passes_flags(cmp_at)
                {
                    break;
                }
                let Some(l) = self.prev(cmp_at) else {
                    break;
                };
                cmp_at = l;
                cmp = self.compare(cmp_at);
            }
        }
        let Some((r, max)) = cmp else {
            return false;
        };
        if max > 1024 || !self.merged.contains_key(&cmp_at) {
            return false;
        }
        let mut data = Vec::new();
        if !matches!(self.walk(cmp_at, site, r, max + 1, &mut data), Ok(None)) {
            return false;
        }
        if cond == 4
            && !matches!(
                self.walk(cmp_at, site, r, min.wrapping_sub(1), &mut data),
                Ok(None)
            )
        {
            return false;
        }
        let mut raw = Vec::new();
        for i in min..=max {
            match self.walk(cmp_at, site, r, i, &mut data) {
                Ok(Some(t)) => raw.push(t),
                Ok(None) => {}
                Err(()) => return false,
            }
        }
        if raw.is_empty() {
            return false;
        }
        self.out.data.extend(data);
        let mut targets = Vec::new();
        for (addr, thumb) in raw {
            let mut st = out.st.clone();
            st.regs[regs::T.index()] = Abs::K(u128::from(thumb));
            for t in self.targets(site, addr, thumb) {
                targets.push(t);
                self.succ(site, t, st.clone());
            }
        }
        // SUBS can overflow on extreme negative selectors. BMI then falls
        // through, so these cases do not prove the jump exhaustive.
        if cond == 4 && min != 0 {
            self.unresolved(
                site,
                UnresolvedKind::IndirectJump,
                "signed index may overflow".into(),
            );
        }
        self.out.tables.push(Table {
            site,
            check: cmp_at,
            max,
            targets,
        });
        true
    }

    fn finish(mut self) -> FnRun {
        for t in &self.out.tables {
            let inside = |l: &Loc| {
                l.thumb == t.site.thumb
                    && l.copy == t.site.copy
                    && l.addr >= t.check.addr
                    && l.addr <= t.site.addr
            };
            let bypass = self.out.branches.iter().any(|(from, to)| {
                !inside(from)
                    && to.thumb == t.site.thumb
                    && to.copy == t.site.copy
                    && to.addr > t.check.addr
                    && to.addr <= t.site.addr
            });
            if bypass {
                self.out.bad_tables.push(t.site);
            }
        }
        let mut s = self.out.summary.unwrap_or(Summary::new(false, 0x7FFF));
        let unresolved_exit = self.out.unresolved.iter().any(|u| {
            matches!(
                u.kind,
                UnresolvedKind::IndirectJump
                    | UnresolvedKind::PointerNoStore
                    | UnresolvedKind::UnknownState
            )
        });
        if !self.rets.is_empty() || unresolved_exit {
            s.returns = true;
        }
        if unresolved_exit {
            s.keep &= AAPCS_KEEP;
            s.psr = false;
        }
        if self.out.writes_psr {
            s.psr = false;
        }
        for st in &self.rets {
            for r in 0..15u8 {
                let same = st.reg(r)
                    == Abs::S(Sym {
                        base: Base::Entry(r),
                        off: 0,
                        align: 0,
                    });
                if !same {
                    s.keep &= !(1 << r);
                }
            }
        }
        s.effects = Rc::from(std::mem::take(&mut self.out.peffects));
        s.writes = self.out.writes || self.out.ptr_store && self.out.ptr_load;
        s.spec = self.out.spec;
        self.out.summary = Some(s);
        self.out
    }
}
