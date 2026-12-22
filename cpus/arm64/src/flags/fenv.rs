//! Saved and restored FP environments: an opt-in rule that lets a save of
//! FPSR to the stack (`fegetenv`) observe nothing, and its restore
//! (`fesetenv`) end no region.
//!
//! A function `F` that saves the environment into a slot of its frame and
//! later restores it from that slot (or from a copy of it) gives FPSR, at
//! the restore's return, the value it had when the save was called: the
//! flags raised in between are overwritten. So the region of a later read
//! goes on from the restore straight to before the save, past everything
//! between them, and the save's `MRS FPSR` is no observation as long as the
//! saved word reaches nothing but such restores.
//!
//! The rule is off by default (the build setting `emit.fenv-windows`): it
//! holds only under assumptions about code the analysis does not see, which
//! a binary cannot prove. They are, in full:
//!
//! 1. Object bounds. Code reaches a stack object only through addresses
//!    derived from that object's own address, the model of the FPCR proof
//!    (`crate::fpcr`): an object starts at an address the code takes as a
//!    value and ends before the next one. A callee's stack arguments and
//!    its caller's frame record (what the frame pointer points at) are
//!    objects of their own.
//! 2. No kept pointers. A callee keeps no pointer argument past its return:
//!    it does not store one where it or other code reads it after the call
//!    returned, so a stack object it was given is out of its reach once it
//!    returns. Callee-saved registers are not arguments (AAPCS64): a callee
//!    only saves and restores them.
//! 3. No reads of indeterminate stack memory. Code reads a stack object
//!    only after it was written as that object: memory given as a call's
//!    indirect result (`x8`) is written by the callee before the callee
//!    reads it, and the frame of a returned function is read by no one
//!    before it is written again.
//!
//! What the analysis checks, by interpreting `F` over its frame:
//!
//! - the save is a call whose target is save-shaped ([`Shape::Save`]) with
//!   `x0` the address of a slot `A` of `F`'s frame;
//! - `A`'s address goes only to the save and to restore-shaped calls
//!   ([`Shape::Restore`]); `F` stores nothing into `A`;
//! - the bytes of the saved FPSR word, in `A` and in every copy `F` makes
//!   of them, reach nothing but restores and plain copies (straight moves
//!   through registers and stores to its own frame); a call given a pointer
//!   into an object holding such bytes must be a restore of a copy that
//!   still holds the latest save, a call whose indirect result (`x8`) is
//!   that object (assumption 3; such a call returns nothing in `x0` and
//!   `x1`, AAPCS64), or a call of this module's code proven not to read
//!   those bytes and not to pass the pointer on ([`arg_use`]);
//! - a value computed from a pointer, or a join of it with another value,
//!   points anywhere in the same object (assumption 1); a pointer held only
//!   in a callee-saved register across a call is no argument of the call
//!   (assumption 2);
//! - a restore counts only when every path to it saved since entry and
//!   copied after the latest save.
//!
//! Paths that leave `F` without a restore, and unwinding through a callee,
//! need nothing: the saved word dies with `F`'s frame (assumption 3), and
//! the walk follows those paths as before.

use std::collections::{BTreeMap, BTreeSet};

use relift_ir::{Block, ExtKind, Flow, Next, Op, Value, Width};

use super::Function;

/// What a function does with the environment at `x0`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Shape {
    /// `fegetenv`: reads FPCR and FPSR, stores FPCR at `[x0]` and FPSR at
    /// `[x0 + 4]` and nowhere else, does no FP, writes neither, and returns.
    Save,
    /// `fesetenv`: on the path where `x0` is a stack address (not
    /// `FE_DFL_ENV`, all ones), loads FPSR's new value from `[x0 + 4]` and
    /// writes it last, reads only `[x0, x0 + 8)`, reads no FPSR, does no FP,
    /// and returns.
    Restore,
}

/// A hint instruction (`NOP`, `BTI`, `PACIASP`, `AUTIASP` and the like).
fn hint(w: u32) -> bool {
    w & 0xffff_f01f == 0xd503_201f
}

/// `RET`, `RETAA` or `RETAB`.
fn ret(w: u32) -> bool {
    w == 0xd65f_03c0 || w == 0xd65f_0bff || w == 0xd65f_0fff
}

/// The most instructions a shaped function has.
const SHAPE_MAX: u64 = 16;

/// The shape of the function at `entry`, from its words (`word` gives none
/// outside the code).
pub fn shape(word: &dyn Fn(u64) -> Option<u32>, entry: u64) -> Option<Shape> {
    if save_shaped(word, entry) {
        Some(Shape::Save)
    } else if restore_shaped(word, entry) {
        Some(Shape::Restore)
    } else {
        None
    }
}

fn save_shaped(word: &dyn Fn(u64) -> Option<u32>, entry: u64) -> bool {
    #[derive(Clone, Copy, PartialEq, Eq)]
    enum R {
        Fpcr,
        Fpsr,
        Other,
    }
    let mut r = [R::Other; 32];
    // Whether x0 still holds the environment's address.
    let mut x0 = true;
    let mut fpsr_at_4 = false;
    for i in 0..SHAPE_MAX {
        let Some(w) = word(entry + 4 * i) else {
            return false;
        };
        if hint(w) {
            continue;
        }
        if ret(w) {
            return fpsr_at_4 && r[0] != R::Fpsr;
        }
        let t = (w & 31) as usize;
        if w & 0xffff_ffe0 == 0xd53b_4400 || w & 0xffff_ffe0 == 0xd53b_4420 {
            // mrs xt, fpcr / fpsr
            r[t] = if w & 0x20 == 0 { R::Fpcr } else { R::Fpsr };
            if t == 0 {
                x0 = false;
            }
            r[31] = R::Other;
            continue;
        }
        if w & 0xffff_83e0 == 0x2900_0000 {
            // stp wt1, wt2, [x0]
            let t2 = ((w >> 10) & 31) as usize;
            if !x0 || r[t] == R::Fpsr {
                return false;
            }
            fpsr_at_4 = r[t2] == R::Fpsr;
            continue;
        }
        if w & 0xffc0_03e0 == 0xb900_0000 {
            // str wt, [x0, #imm]
            let off = ((w >> 10) & 0xfff) * 4;
            if !x0 || off > 4 || (r[t] == R::Fpsr && off != 4) {
                return false;
            }
            if off == 4 {
                fpsr_at_4 = r[t] == R::Fpsr;
            }
            continue;
        }
        if w == 0x5280_0000 || w == 0x2a1f_03e0 {
            // mov w0, #0
            r[0] = R::Other;
            x0 = false;
            continue;
        }
        return false;
    }
    false
}

fn restore_shaped(word: &dyn Fn(u64) -> Option<u32>, entry: u64) -> bool {
    #[derive(Clone, Copy, PartialEq, Eq)]
    enum R {
        Zero,
        Mem(u32),
        Other,
    }
    let mut r = [R::Other; 32];
    r[31] = R::Zero;
    let mut x0 = true;
    // Whether the flags hold `cmn x0, #1`, which is false for a stack
    // address.
    let mut cmn = false;
    let mut fpsr = None;
    let mut pc = entry;
    for _ in 0..SHAPE_MAX {
        let Some(w) = word(pc) else {
            return false;
        };
        pc += 4;
        if hint(w) {
            continue;
        }
        if ret(w) {
            return fpsr == Some(R::Mem(4));
        }
        let t = (w & 31) as usize;
        let set = |r: &mut [R; 32], x0: &mut bool, d: usize, v: R| {
            if d != 31 {
                r[d] = v;
            }
            if d == 0 {
                *x0 = false;
            }
        };
        if w & 0x7fff_ffe0 == 0x5280_0000 || w & 0x7fff_ffe0 == 0x2a1f_03e0 {
            // movz xd/wd, #0; mov wd, wzr
            set(&mut r, &mut x0, t, R::Zero);
            continue;
        }
        if w == 0xb100_041f {
            if !x0 {
                return false;
            }
            cmn = true;
            continue;
        }
        if w & 0xff00_001f == 0x5400_0000 {
            // b.eq: not taken after cmn x0, #1.
            if !cmn {
                return false;
            }
            continue;
        }
        if w & 0xffff_83e0 == 0x2940_0000 {
            // ldp wt1, wt2, [x0]
            if !x0 {
                return false;
            }
            let t2 = ((w >> 10) & 31) as usize;
            set(&mut r, &mut x0, t, R::Mem(0));
            set(&mut r, &mut x0, t2, R::Mem(4));
            continue;
        }
        if w & 0xffc0_03e0 == 0xb940_0000 {
            // ldr wt, [x0, #imm]
            let off = ((w >> 10) & 0xfff) * 4;
            if !x0 || off > 4 {
                return false;
            }
            set(&mut r, &mut x0, t, R::Mem(off));
            continue;
        }
        if w & 0xffff_ffe0 == 0xd51b_4400 {
            // msr fpcr, xt
            continue;
        }
        if w & 0xffff_ffe0 == 0xd51b_4420 {
            // msr fpsr, xt
            fpsr = Some(r[t]);
            continue;
        }
        return false;
    }
    false
}

/// What one pointer argument's callee does through it.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Uses {
    /// The byte ranges it may read, relative to the pointer.
    pub reads: Vec<(i64, i64)>,
    /// Whether it may read any byte of the object.
    pub all: bool,
    /// Whether it may return a pointer into the object (in `x0` or `x1`).
    pub returns: bool,
}

/// What a function does through its pointer arguments `x0` to `x8`; `None`
/// for an argument it may pass on or keep (or one the analysis cannot
/// follow).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ArgUse {
    /// By argument register.
    pub regs: [Option<Uses>; 9],
}

impl ArgUse {
    /// The use of a shaped function: a save reads nothing through `x0`, a
    /// restore reads the 8 bytes there.
    pub fn of(s: Shape) -> ArgUse {
        let mut u = ArgUse::default();
        for r in &mut u.regs {
            *r = Some(Uses::default());
        }
        if s == Shape::Restore {
            u.regs[0] = Some(Uses {
                reads: vec![(0, 8)],
                ..Uses::default()
            });
        }
        u
    }

    /// Whether a call may return a pointer derived from argument `r`.
    pub fn returns(&self, r: usize) -> bool {
        self.regs
            .get(r)
            .and_then(Option::as_ref)
            .is_none_or(|u| u.returns)
    }

    /// Whether a call may read bytes `lo..hi` relative to argument `r`.
    pub fn reads(&self, r: usize, lo: i64, hi: i64) -> bool {
        match self.regs.get(r).and_then(Option::as_ref) {
            None => true,
            Some(u) => u.all || u.reads.iter().any(|&(a, b)| a < hi && lo < b),
        }
    }
}

/// What [`windows`] needs to know about call targets.
pub struct EnvCx<'a> {
    /// The shape of the function a direct call target runs (through a PLT
    /// stub to its symbol's definitions).
    pub shape: &'a dyn Fn(u64) -> Option<Shape>,
    /// What a direct call target does through its pointer arguments, when
    /// the analysis knows it.
    pub uses: &'a dyn Fn(u64) -> Option<ArgUse>,
}

/// One save and its restores in a function: call addresses.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Window {
    /// The save.
    pub save: u64,
    /// The restores that give FPSR the value it had at the save.
    pub restores: Vec<u64>,
}

/// What a pointer is relative to.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
enum Base {
    /// The stack pointer at the function's entry.
    Frame,
    /// Argument register `x<n>` at the entry.
    Arg(u8),
}

/// An abstract value.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum V {
    Top,
    K(u128),
    /// A pointer at a known offset.
    P(Base, i64),
    /// A pointer into the object holding this offset, at an unknown one.
    Any(Base, i64),
}

impl V {
    fn ptr(self) -> Option<(Base, i64)> {
        match self {
            V::P(b, o) | V::Any(b, o) => Some((b, o)),
            _ => None,
        }
    }
}

/// A byte of the saved FPSR word: which byte, and whether it is from the
/// latest save.
type Tb = Option<(u8, bool)>;

/// A byte whose place in the word is lost.
const MIXED: u8 = u8::MAX;

/// The registers tracked: `x0` to `x30` and `sp`.
const NREGS: usize = 32;
const SP: usize = 31;
const FP: usize = 29;

#[derive(Clone, Debug, PartialEq, Eq)]
struct St {
    regs: [V; NREGS],
    taint: [[Tb; 8]; NREGS],
    /// Bytes of the frame holding the saved word (copies; the slot itself
    /// is [`Run::slot`]).
    mem: BTreeMap<i64, (u8, bool)>,
    /// Whether the slot holds the latest save.
    saved: bool,
}

fn join_tb(a: Tb, b: Tb) -> Tb {
    match (a, b) {
        (None, None) => None,
        (Some((i, _)), None) | (None, Some((i, _))) => Some((i, false)),
        (Some((i, f)), Some((j, g))) => Some((if i == j { i } else { MIXED }, f && g)),
    }
}

/// How a run interprets the function.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Mode {
    /// The argument summary.
    Args,
    /// The frame values only (objects and escapes).
    Values,
    /// The saved word from the save at this call, into slot `a`.
    Taint { save: u64, a: i64 },
}

struct Run<'a, 'b> {
    f: &'a Function<'b>,
    tables: &'a BTreeMap<u64, Vec<u64>>,
    cx: Option<&'a EnvCx<'a>>,
    mode: Mode,
    /// Offsets the code takes as values (object starts).
    taken: BTreeSet<i64>,
    /// Offsets whose objects code the analysis does not follow may reach.
    wild: BTreeSet<i64>,
    /// Frame bytes that ever held the saved word.
    ever: BTreeSet<i64>,
    /// By argument: whether it is passed on, and its reads.
    passes: [bool; 9],
    uses: [Uses; 9],
    /// Saves found: call address and slot.
    saves: Vec<(u64, i64)>,
    restores: BTreeSet<u64>,
    fail: bool,
}

impl Run<'_, '_> {
    fn lose(&mut self, v: V) {
        match v.ptr() {
            Some((Base::Frame, o)) => {
                self.wild.insert(o);
            }
            Some((Base::Arg(r), _)) => self.passes[r as usize] = true,
            None => {}
        }
    }

    /// A value computed from (or joined of) `a` and `b`: a pointer combined
    /// with a value that is no pointer, or with one into the same object,
    /// may point anywhere in that object (object bounds); pointers into
    /// different objects are lost.
    fn mix(&mut self, a: V, b: V) -> V {
        let same = |x: (Base, i64), y: (Base, i64)| match (x.0, y.0) {
            (Base::Frame, Base::Frame) => self.object(x.1) == self.object(y.1),
            (p, q) => p == q,
        };
        match (a.ptr(), b.ptr()) {
            (Some(x), Some(y)) if same(x, y) => V::Any(x.0, x.1),
            (Some(x), None) | (None, Some(x)) => V::Any(x.0, x.1),
            (None, None) => V::Top,
            (Some(_), Some(_)) => {
                self.lose(a);
                self.lose(b);
                V::Top
            }
        }
    }

    /// The object holding frame offset `k`.
    fn object(&self, k: i64) -> (i64, i64) {
        let lo = self
            .taken
            .range(..=k)
            .next_back()
            .copied()
            .unwrap_or(i64::MIN);
        let hi = self
            .taken
            .range(k.saturating_add(1)..)
            .next()
            .copied()
            .unwrap_or(i64::MAX);
        (lo, hi)
    }

    fn slot(&self) -> Option<i64> {
        match self.mode {
            Mode::Taint { a, .. } => Some(a),
            _ => None,
        }
    }

    /// Whether object `(lo, hi)` holds the slot or a byte of the word.
    fn sensitive(&self, st: &St, (lo, hi): (i64, i64)) -> bool {
        self.slot().is_some_and(|a| lo < a + 8 && a < hi) || st.mem.range(lo..hi).next().is_some()
    }

    fn stale(st: &mut St, (lo, hi): (i64, i64)) {
        for (_, t) in st.mem.range_mut(lo..hi) {
            t.1 = false;
        }
    }

    fn load(&mut self, st: &St, addr: V, n: usize) -> [Tb; 16] {
        let mut out = [None; 16];
        match (self.mode, addr) {
            (Mode::Args, V::P(Base::Arg(r), o)) => {
                self.uses[r as usize].reads.push((o, o + n as i64));
            }
            (Mode::Args, V::Any(Base::Arg(r), _)) => self.uses[r as usize].all = true,
            (Mode::Taint { a, .. }, V::P(Base::Frame, k)) => {
                for (j, t) in out.iter_mut().enumerate().take(n) {
                    let at = k + j as i64;
                    *t = if (a + 4..a + 8).contains(&at) {
                        Some(((at - a - 4) as u8, st.saved))
                    } else {
                        st.mem.get(&at).copied()
                    };
                }
            }
            (Mode::Taint { a, .. }, V::Any(Base::Frame, k)) => {
                let (lo, hi) = self.object(k);
                if (lo < a + 8 && a + 4 < hi) || st.mem.range(lo..hi).next().is_some() {
                    for t in out.iter_mut().take(n) {
                        *t = Some((MIXED, false));
                    }
                }
            }
            _ => {}
        }
        out
    }

    fn store(&mut self, st: &mut St, addr: V, n: usize, tv: &[Tb; 16]) {
        let Mode::Taint { a, .. } = self.mode else {
            return;
        };
        let tainted = tv.iter().any(Option::is_some);
        match addr {
            V::P(Base::Frame, k) => {
                if k < a + 8 && a < k + n as i64 {
                    self.fail = true;
                    return;
                }
                for (j, t) in tv.iter().enumerate().take(n) {
                    let at = k + j as i64;
                    match t {
                        Some(t) => {
                            st.mem.insert(at, *t);
                            self.ever.insert(at);
                        }
                        None => {
                            st.mem.remove(&at);
                        }
                    }
                }
            }
            V::Any(Base::Frame, k) => {
                let obj = self.object(k);
                if tainted || (obj.0 < a + 8 && a < obj.1) {
                    self.fail = true;
                    return;
                }
                Self::stale(st, obj);
            }
            _ => {
                if tainted {
                    self.fail = true;
                }
            }
        }
    }

    /// What a call at `pc` to `target` may return in `x0` and `x1`: a
    /// pointer into the frame object it was given, when it may return one
    /// derived from its arguments. Pointers into several objects are lost.
    fn returned(&mut self, target: Option<u64>, st: &St) -> V {
        if self.mode == Mode::Args {
            return V::Top;
        }
        let uses = target.and_then(|t| self.cx.and_then(|c| (c.uses)(t)));
        let mut out: Option<i64> = None;
        let mut several = false;
        // Not x8: a function with an indirect result there returns nothing
        // in x0 and x1 (AAPCS64).
        for (r, v) in st.regs.iter().enumerate().take(8) {
            if let Some((Base::Frame, k)) = v.ptr()
                && uses.as_ref().is_none_or(|u| u.returns(r))
            {
                match out {
                    Some(o) if self.object(o) != self.object(k) => several = true,
                    _ => out = Some(k),
                }
            }
        }
        match out {
            Some(_) if several => {
                for &v in &st.regs[..8] {
                    if matches!(v.ptr(), Some((Base::Frame, _))) {
                        self.lose(v);
                    }
                }
                V::Top
            }
            Some(k) => V::Any(Base::Frame, k),
            None => V::Top,
        }
    }

    /// The checks of a call (or a tail transfer, `ret` none) at `pc` to
    /// `target`, with `st` the state after the block's instructions.
    fn call(&mut self, pc: u64, target: Option<u64>, st: &mut St) {
        match self.mode {
            Mode::Args => {
                for &v in &st.regs[..=8] {
                    if matches!(v.ptr(), Some((Base::Arg(_), _))) {
                        self.lose(v);
                    }
                }
            }
            Mode::Values => {
                if let (Some(t), Some(cx), V::P(Base::Frame, a)) = (target, self.cx, st.regs[0])
                    && (cx.shape)(t) == Some(Shape::Save)
                {
                    self.saves.push((pc, a));
                }
            }
            Mode::Taint { save, a } => {
                let cx = self.cx;
                let shape = target.and_then(|t| cx.and_then(|c| (c.shape)(t)));
                for r in 0..=8 {
                    if st.taint[r].iter().any(Option::is_some) {
                        self.fail = true;
                        return;
                    }
                    let Some((Base::Frame, k)) = st.regs[r].ptr() else {
                        continue;
                    };
                    let obj = self.object(k);
                    if !self.sensitive(st, obj) {
                        continue;
                    }
                    // A pointer at an unknown offset into the object.
                    let exact = matches!(st.regs[r], V::P(..));
                    if exact && r == 0 && pc == save && k == a {
                        continue;
                    }
                    let fresh = (k == a && st.saved)
                        || (0..4).all(|i| st.mem.get(&(k + 4 + i)) == Some(&(i as u8, true)));
                    if exact && r == 0 && shape == Some(Shape::Restore) && fresh {
                        self.restores.insert(pc);
                        continue;
                    }
                    if obj.0 < a + 8 && a < obj.1 {
                        self.fail = true;
                        return;
                    }
                    if r == 8 {
                        Self::stale(st, obj);
                        continue;
                    }
                    let uses = target.and_then(|t| cx.and_then(|c| (c.uses)(t)));
                    let Some(u) = uses else {
                        self.fail = true;
                        return;
                    };
                    let bytes: Vec<i64> = st.mem.range(obj.0..obj.1).map(|(&j, _)| j).collect();
                    let read = if exact {
                        bytes.iter().any(|&j| u.reads(r, j - k, j - k + 1))
                    } else {
                        u.reads(r, i64::MIN / 2, i64::MAX / 2)
                    };
                    if read {
                        self.fail = true;
                        return;
                    }
                    Self::stale(st, obj);
                }
                if pc == save {
                    st.saved = true;
                    Self::stale(st, (i64::MIN, i64::MAX));
                }
            }
        }
    }

    /// Runs one instruction's block from `st`; gives the successors in the
    /// function with their states.
    fn step(&mut self, pc: u64, b: &Block, st: &St) -> Vec<(u64, St)> {
        use relift_ir::interp::{eval_bin, eval_un};
        let n = b.insts.len();
        let mut vals: Vec<V> = Vec::with_capacity(n);
        let mut tv: Vec<[Tb; 16]> = Vec::with_capacity(n);
        let mut out = st.clone();
        let mut sets: Vec<(usize, V, [Tb; 16])> = Vec::new();
        let taint = matches!(self.mode, Mode::Taint { .. });
        let wd = |x: Value| b.width_of(x).unwrap_or(Width::W64);
        for inst in &b.insts {
            let w = inst.width.unwrap_or(Width::W64);
            let mut t = [None; 16];
            let opv = |x: Value| vals[x.index()];
            let opt = |x: Value| tv[x.index()];
            let any_t = |xs: &[Value], tv: &Vec<[Tb; 16]>| {
                xs.iter().any(|x| tv[x.index()].iter().any(Option::is_some))
            };
            let v = match &inst.op {
                Op::Const(c) => V::K(c.get() & w.mask()),
                Op::Get(r) => {
                    let i = r.index();
                    if i < NREGS {
                        t[..8].copy_from_slice(&st.taint[i]);
                        st.regs[i]
                    } else {
                        V::Top
                    }
                }
                Op::Set(r, x) => {
                    let i = r.index();
                    if i < NREGS {
                        sets.push((i, opv(*x), opt(*x)));
                    } else {
                        let v = opv(*x);
                        self.lose(v);
                        if any_t(&[*x], &tv) {
                            self.fail = true;
                        }
                    }
                    V::Top
                }
                Op::Bin(op, x, y) => {
                    let (a, c) = (opv(*x), opv(*y));
                    // The saved word's bytes survive an `and` with a
                    // constant where it keeps bits, and are mixed by any
                    // other operation; only a use of the result observes
                    // them.
                    let nb = (w.bits() as usize).div_ceil(8);
                    let (sx, sy) = (opt(*x), opt(*y));
                    for j in 0..nb {
                        let keep = |v: V, s: &[Tb; 16], o: &[Tb; 16]| match (op, v) {
                            (relift_ir::BinOp::And, V::K(m)) => {
                                if (m >> (8 * j)) & 0xff == 0 {
                                    None
                                } else {
                                    o[j]
                                }
                            }
                            _ => s[j].or(o[j]).map(|_| (MIXED, false)),
                        };
                        t[j] = match (op, a, c) {
                            (relift_ir::BinOp::And, V::K(_), _) => keep(a, &sx, &sy),
                            (relift_ir::BinOp::And, _, V::K(_)) => keep(c, &sy, &sx),
                            _ => sx[j].or(sy[j]).map(|_| (MIXED, false)),
                        };
                    }
                    use relift_ir::BinOp::{AShr, Add, LShr, Or, RotR, Shl, Sub, Xor};
                    match (op, a, c) {
                        (_, V::K(p), V::K(q)) => V::K(eval_bin(*op, p, q, w)),
                        // A move: orr xd, xzr, xm (of xm shifted by 0).
                        (Or | Xor, V::K(0), v)
                        | (Or | Xor | Sub | Shl | LShr | AShr | RotR, v, V::K(0)) => v,
                        (Add, V::P(bs, o), V::K(k)) | (Add, V::K(k), V::P(bs, o)) => {
                            V::P(bs, o.wrapping_add(k as u64 as i64))
                        }
                        (Sub, V::P(bs, o), V::K(k)) => V::P(bs, o.wrapping_sub(k as u64 as i64)),
                        (Add, V::P(bs, o) | V::Any(bs, o), V::Top | V::K(_) | V::Any(..))
                        | (Add, V::Top | V::K(_), V::P(bs, o) | V::Any(bs, o)) => {
                            if a.ptr().is_some() {
                                self.lose(c);
                            }
                            V::Any(bs, o)
                        }
                        (Sub, V::P(p, _), V::P(q, _)) if p == q => V::Top,
                        _ => self.mix(a, c),
                    }
                }
                Op::Un(op, x) => {
                    if any_t(&[*x], &tv) {
                        let nb = (w.bits() as usize).div_ceil(8);
                        for b in t.iter_mut().take(nb) {
                            *b = Some((MIXED, false));
                        }
                    }
                    match opv(*x) {
                        V::K(p) => V::K(eval_un(*op, p, w)),
                        v => self.mix(v, V::Top),
                    }
                }
                Op::Cmp(_, x, y) => {
                    if any_t(&[*x, *y], &tv) {
                        self.fail = true;
                    }
                    V::Top
                }
                Op::Select(c, x, y) => {
                    if any_t(&[*c], &tv) {
                        self.fail = true;
                    }
                    if any_t(&[*x, *y], &tv) {
                        let nb = (w.bits() as usize).div_ceil(8);
                        for b in t.iter_mut().take(nb) {
                            *b = Some((MIXED, false));
                        }
                    }
                    let (a, d) = (opv(*x), opv(*y));
                    if a == d { a } else { self.mix(a, d) }
                }
                Op::Ext(kind, x) => {
                    let s = opt(*x);
                    let tainted = s.iter().any(Option::is_some);
                    if *kind == ExtKind::Zero || !tainted {
                        t = s;
                    } else {
                        for b in t.iter_mut().take((w.bits() as usize).div_ceil(8)) {
                            *b = Some((MIXED, false));
                        }
                    }
                    match opv(*x) {
                        V::K(p) if *kind == ExtKind::Sign => {
                            V::K(super::sext(p, wd(*x)) & w.mask())
                        }
                        v => v,
                    }
                }
                Op::Extract(x, lo) => {
                    let s = opt(*x);
                    let nb = (w.bits() as usize).div_ceil(8);
                    if lo % 8 == 0 {
                        let off = *lo as usize / 8;
                        for (j, b) in t.iter_mut().enumerate().take(nb) {
                            *b = s.get(off + j).copied().flatten();
                        }
                    } else if s.iter().any(Option::is_some) {
                        for b in t.iter_mut().take(nb) {
                            *b = Some((MIXED, false));
                        }
                    }
                    match opv(*x) {
                        V::K(p) => V::K((p >> lo) & w.mask()),
                        v @ (V::P(..) | V::Any(..)) if *lo == 0 && w.bits() >= 64 => v,
                        v => self.mix(v, V::Top),
                    }
                }
                Op::Concat(h, l) => {
                    let (sh, sl) = (opt(*h), opt(*l));
                    let lb = wd(*l).bits();
                    if lb % 8 == 0 {
                        let off = lb as usize / 8;
                        for j in 0..16 {
                            t[j] = if j < off {
                                sl[j]
                            } else {
                                sh.get(j - off).copied().flatten()
                            };
                        }
                    } else if sh.iter().chain(&sl).any(Option::is_some) {
                        t = [Some((MIXED, false)); 16];
                    }
                    self.mix(opv(*h), opv(*l))
                }
                Op::Load { addr, .. }
                | Op::LoadExclusive { addr, .. }
                | Op::IoLoad { addr, .. } => {
                    if any_t(&[*addr], &tv) {
                        self.fail = true;
                    }
                    let nb = (w.bits() as usize).div_ceil(8);
                    t = self.load(&out, opv(*addr), nb);
                    V::Top
                }
                Op::Store { addr, value, .. }
                | Op::StoreExclusive { addr, value, .. }
                | Op::IoStore { addr, value, .. } => {
                    if any_t(&[*addr], &tv) {
                        self.fail = true;
                    }
                    self.lose(opv(*value));
                    let nb = (wd(*value).bits() as usize).div_ceil(8);
                    let s = opt(*value);
                    let a = opv(*addr);
                    self.store(&mut out, a, nb, &s);
                    V::Top
                }
                Op::AtomicRmw { addr, value, .. } | Op::CompareSwap { addr, value, .. } => {
                    if any_t(&inst.op.operands(), &tv) {
                        self.fail = true;
                    }
                    self.lose(opv(*value));
                    let a = opv(*addr);
                    let nb = (wd(*value).bits() as usize).div_ceil(8);
                    t = self.load(&out, a, nb);
                    self.store(&mut out, a, nb, &[None; 16]);
                    V::Top
                }
                Op::Pac { .. } => {
                    if any_t(&inst.op.operands(), &tv) {
                        self.fail = true;
                    }
                    V::Top
                }
                op => {
                    let xs = op.operands();
                    if any_t(&xs, &tv) {
                        self.fail = true;
                    }
                    for x in xs {
                        self.lose(opv(x));
                    }
                    V::Top
                }
            };
            if !taint {
                t = [None; 16];
            }
            vals.push(v);
            tv.push(t);
        }
        for (i, v, t) in sets {
            if i != FP
                && i != SP
                && self.mode != Mode::Args
                && let V::P(Base::Frame, k) = v
            {
                self.taken.insert(k);
            }
            if t[8..].iter().any(Option::is_some) {
                self.fail = true;
            }
            out.regs[i] = v;
            out.taint[i].copy_from_slice(&t[..8]);
        }
        if self.mode != Mode::Args && !matches!(out.regs[SP], V::P(Base::Frame, _)) {
            self.fail = true;
        }
        let cond_tainted = |c: Value| tv[c.index()].iter().any(Option::is_some);
        let f = self.f;
        let inside = |a: u64| f.insts.contains_key(&a);
        let mut succs = Vec::new();
        let leave = |run: &mut Self, out: &mut St, target: Option<u64>| {
            run.call(pc, target, out);
            if run.mode == Mode::Args {
                return;
            }
            for t in &out.taint[..8] {
                if t.iter().any(Option::is_some) {
                    run.fail = true;
                }
            }
        };
        match (b.exit.flow, b.exit.next) {
            (Flow::Call { ret }, next) => {
                let target = match next {
                    Next::Const(t) => Some(t),
                    Next::Dynamic(x) => {
                        if cond_tainted(x) {
                            self.fail = true;
                        }
                        None
                    }
                    Next::Select { .. } => None,
                };
                let back = self.returned(target, &out);
                self.call(pc, target, &mut out);
                for r in (0..=18).chain([30]) {
                    out.regs[r] = V::Top;
                    out.taint[r] = [None; 8];
                }
                out.regs[0] = back;
                out.regs[1] = back;
                succs.push(ret);
            }
            (Flow::Return, _) => {
                // The results are x0 and x1 (AAPCS64; a larger result goes
                // through memory at x8).
                for &v in &out.regs[..2] {
                    match (self.mode, v.ptr()) {
                        (Mode::Args, Some((Base::Arg(q), _))) => {
                            self.uses[q as usize].returns = true
                        }
                        (Mode::Args, _) => {}
                        (_, _) => self.lose(v),
                    }
                }
                if self.mode != Mode::Args && out.taint[..8].iter().flatten().any(Option::is_some) {
                    self.fail = true;
                }
                return Vec::new();
            }
            (flow, next) => {
                let mut ts = Vec::new();
                match next {
                    Next::Const(t) => ts.push(t),
                    Next::Select {
                        cond,
                        taken,
                        not_taken,
                    } => {
                        if cond_tainted(cond) {
                            self.fail = true;
                        }
                        ts.extend([taken, not_taken]);
                    }
                    Next::Dynamic(x) => {
                        if cond_tainted(x) {
                            self.fail = true;
                        }
                        match self.tables.get(&pc) {
                            Some(t) => ts.extend(t.iter().copied()),
                            None => {
                                self.fail = true;
                                self.passes = [true; 9];
                                return Vec::new();
                            }
                        }
                    }
                }
                if let Flow::Trap(_) = flow {
                    // A system call: what a call leaves.
                    let back = self.returned(None, &out);
                    self.call(pc, None, &mut out);
                    for r in 0..=18 {
                        out.regs[r] = V::Top;
                        out.taint[r] = [None; 8];
                    }
                    out.regs[0] = back;
                    out.regs[1] = back;
                }
                for t in ts {
                    if inside(t) {
                        succs.push(t);
                    } else {
                        // A tail transfer: the frame is given up.
                        let mut o = out.clone();
                        leave(self, &mut o, Some(t));
                    }
                }
            }
        }
        succs.into_iter().map(|s| (s, out.clone())).collect()
    }

    fn join(&mut self, into: &mut St, from: &St) -> bool {
        let mut changed = false;
        for r in 0..NREGS {
            if into.regs[r] != from.regs[r] {
                let (a, b) = (into.regs[r], from.regs[r]);
                // Top stays Top, which keeps the join monotone: a pointer
                // joined into it is lost.
                let j = if a == V::Top {
                    self.lose(b);
                    V::Top
                } else {
                    self.mix(a, b)
                };
                if j != a {
                    into.regs[r] = j;
                    changed = true;
                }
            }
            for j in 0..8 {
                let t = join_tb(into.taint[r][j], from.taint[r][j]);
                if t != into.taint[r][j] {
                    into.taint[r][j] = t;
                    changed = true;
                }
            }
        }
        let keys: BTreeSet<i64> = into.mem.keys().chain(from.mem.keys()).copied().collect();
        for k in keys {
            let t = join_tb(into.mem.get(&k).copied(), from.mem.get(&k).copied());
            if t != into.mem.get(&k).copied() {
                if let Some(t) = t {
                    into.mem.insert(k, t);
                }
                changed = true;
            }
        }
        if into.saved && !from.saved {
            into.saved = false;
            changed = true;
        }
        changed
    }

    /// Interprets the whole function from its entry with `init`.
    fn run(&mut self, init: St) {
        // Code no other instruction reaches (a landing pad) starts with
        // nothing known: the rule does not apply there.
        let mut reached: BTreeSet<u64> = BTreeSet::new();
        for (&pc, b) in &self.f.insts {
            let Some(b) = b else {
                self.fail = true;
                self.passes = [true; 9];
                return;
            };
            match (b.exit.flow, b.exit.next) {
                (Flow::Call { ret }, _) => {
                    reached.insert(ret);
                }
                (Flow::Return, _) => {}
                (_, Next::Const(t)) => {
                    reached.insert(t);
                }
                (
                    _,
                    Next::Select {
                        taken, not_taken, ..
                    },
                ) => {
                    reached.extend([taken, not_taken]);
                }
                (_, Next::Dynamic(_)) => {
                    reached.extend(self.tables.get(&pc).into_iter().flatten().copied());
                }
            }
        }
        if self
            .f
            .insts
            .keys()
            .any(|&pc| pc != self.f.entry && !reached.contains(&pc))
        {
            self.fail = true;
            self.passes = [true; 9];
            return;
        }
        let mut ins: BTreeMap<u64, St> = BTreeMap::from([(self.f.entry, init)]);
        let mut work = vec![self.f.entry];
        let mut steps = 0usize;
        while let Some(pc) = work.pop() {
            steps += 1;
            if steps > STEPS || (self.fail && self.mode != Mode::Args) {
                self.fail = true;
                self.passes = [true; 9];
                return;
            }
            let Some(Some(b)) = self.f.insts.get(&pc) else {
                continue;
            };
            let st = ins[&pc].clone();
            for (s, o) in self.step(pc, b, &st) {
                match ins.get_mut(&s) {
                    None => {
                        ins.insert(s, o);
                        work.push(s);
                    }
                    Some(e) => {
                        let mut e2 = e.clone();
                        if self.join(&mut e2, &o) {
                            *ins.get_mut(&s).expect("present") = e2;
                            work.push(s);
                        }
                    }
                }
            }
        }
    }
}

/// The most instruction visits of one run.
const STEPS: usize = 1 << 18;

fn init(mode: Mode) -> St {
    let mut regs = [V::Top; NREGS];
    regs[SP] = V::P(Base::Frame, 0);
    if mode == Mode::Args {
        for (r, v) in regs.iter_mut().enumerate().take(9) {
            *v = V::P(Base::Arg(r as u8), 0);
        }
    }
    St {
        regs,
        taint: [[None; 8]; NREGS],
        mem: BTreeMap::new(),
        saved: false,
    }
}

fn new_run<'a, 'b>(
    f: &'a Function<'b>,
    tables: &'a BTreeMap<u64, Vec<u64>>,
    cx: Option<&'a EnvCx<'a>>,
    mode: Mode,
) -> Run<'a, 'b> {
    Run {
        f,
        tables,
        cx,
        mode,
        taken: BTreeSet::new(),
        wild: BTreeSet::new(),
        ever: BTreeSet::new(),
        passes: [false; 9],
        uses: Default::default(),
        saves: Vec::new(),
        restores: BTreeSet::new(),
        fail: false,
    }
}

/// What `f` (with jump tables `tables`) does through its pointer
/// arguments.
pub fn arg_use(f: &Function<'_>, tables: &BTreeMap<u64, Vec<u64>>) -> ArgUse {
    let mut run = new_run(f, tables, None, Mode::Args);
    run.run(init(Mode::Args));
    let mut out = ArgUse::default();
    for r in 0..9 {
        if !run.passes[r] {
            out.regs[r] = Some(std::mem::take(&mut run.uses[r]));
        }
    }
    out
}

/// Whether `f` calls a save-shaped function directly.
fn calls_a_save(f: &Function<'_>, cx: &EnvCx<'_>) -> bool {
    f.insts.values().flatten().any(|b| {
        matches!((b.exit.flow, b.exit.next), (Flow::Call { .. }, Next::Const(t)) if (cx.shape)(t) == Some(Shape::Save))
    })
}

/// The saves of `f` (with jump tables `tables`) that observe nothing, with
/// their restores, under the assumptions of this module.
pub fn windows(f: &Function<'_>, tables: &BTreeMap<u64, Vec<u64>>, cx: &EnvCx<'_>) -> Vec<Window> {
    if !calls_a_save(f, cx) {
        return Vec::new();
    }
    let mut values = new_run(f, tables, Some(cx), Mode::Values);
    values.run(init(Mode::Values));
    if values.fail {
        return Vec::new();
    }
    let saves = std::mem::take(&mut values.saves);
    let mut out = Vec::new();
    let mut seen = BTreeSet::new();
    for (save, a) in saves {
        if !seen.insert(save) {
            continue;
        }
        let mut run = new_run(f, tables, Some(cx), Mode::Taint { save, a });
        run.taken = values.taken.clone();
        run.wild = values.wild.clone();
        if !run.taken.contains(&a) {
            continue;
        }
        run.run(init(run.mode));
        if run.fail {
            continue;
        }
        let objects: Vec<(i64, i64)> = run.wild.iter().map(|&k| run.object(k)).collect();
        let reached = objects
            .iter()
            .any(|&(lo, hi)| (lo < a + 8 && a < hi) || run.ever.range(lo..hi).next().is_some());
        if reached {
            continue;
        }
        out.push(Window {
            save,
            restores: run.restores.into_iter().collect(),
        });
    }
    out
}

#[cfg(test)]
mod tests {
    use std::collections::{BTreeMap, BTreeSet};

    use super::*;
    use crate::cpu::{Cpu, Va};
    use crate::decode::Features;
    use crate::flags::{Context, region, summarize};
    use crate::lift::lift;

    const ALL: Cpu = Cpu::new(Features::ALL, Va::BITS39);
    const RET: u32 = 0xd65f_03c0;

    #[test]
    fn compares_and_min_max_lifted_for_the_emitter_raise_flags() {
        for (insn, word) in [
            ("fcmp s1, s0", 0x1e20_2020),
            ("fcmpe d1, d0", 0x1e60_2030),
            ("fcmeq v0.4s, v1.4s, v2.4s", 0x4e22_e420),
            ("fmax s0, s1, s0", 0x1e20_4820),
            ("fminnm d0, d1, d0", 0x1e60_7820),
        ] {
            let block = crate::lift::lift_for_emit(word, 0x1000, &ALL).expect("instruction lifts");
            assert!(crate::flags::raises(&block), "{insn} ({word:#010x})");
            assert!(
                block.insts.iter().any(|i| matches!(&i.op, Op::Intrinsic(call) if call.name == crate::lift::system::FP_RAISE)),
                "{insn} ({word:#010x}) emits no FPSR raise"
            );
        }
    }

    /// fegetenv: mrs x1, fpcr; mrs x2, fpsr; stp w1, w2, [x0]; mov w0, #0.
    const GETENV: [u32; 5] = [0xd53b_4401, 0xd53b_4422, 0x2900_0801, 0x5280_0000, RET];
    /// fesetenv: mov x1, #0; mov x2, #0; cmn x0, #1; b.eq 1f; ldp w1, w2,
    /// [x0]; 1: msr fpcr, x1; msr fpsr, x2; mov w0, #0.
    const SETENV: [u32; 9] = [
        0xd280_0001,
        0xd280_0002,
        0xb100_041f,
        0x5400_0040,
        0x2940_0801,
        0xd51b_4401,
        0xd51b_4422,
        0x5280_0000,
        RET,
    ];
    /// 1.0 / 0.0.
    const FDIV: [u32; 4] = [0x1e2e_1001, 0x1e27_03e2, 0x1e22_1820, RET];
    /// str wzr, [x1]: writes through its second argument only.
    const WRONLY: [u32; 2] = [0xb900_003f, RET];
    /// ldr w2, [x1, #4]; str w2, [x0]: reads the FPSR word of its second
    /// argument.
    const READER: [u32; 3] = [0xb940_0422, 0xb900_0002, RET];

    const SAVE: u64 = 0x3000;
    const RESTORE: u64 = 0x3100;
    const W: u64 = 0x2000;

    fn bl(from: u64, to: u64) -> u32 {
        0x9400_0000 | ((to.wrapping_sub(from) >> 2) as u32 & 0x3ff_ffff)
    }

    /// add xd, sp, #imm
    fn add_sp(d: u32, imm: u32) -> u32 {
        0x9100_03e0 | (imm << 10) | d
    }

    struct Prog {
        fns: Vec<(u64, Vec<u32>, Vec<relift_ir::Block>)>,
    }

    impl Prog {
        fn new(parts: &[(u64, Vec<u32>)]) -> Prog {
            Prog {
                fns: parts
                    .iter()
                    .map(|(e, w)| {
                        let b = w
                            .iter()
                            .enumerate()
                            .map(|(i, x)| lift(*x, e + 4 * i as u64, &ALL).expect("lifts"))
                            .collect();
                        (*e, w.clone(), b)
                    })
                    .collect(),
            }
        }

        fn word(&self, pc: u64) -> Option<u32> {
            self.fns.iter().find_map(|(e, w, _)| {
                (pc >= *e && pc < e + 4 * w.len() as u64).then(|| w[((pc - e) / 4) as usize])
            })
        }

        fn func<'a>(&'a self, entry: u64, raw: &'a dyn Fn(u64) -> u32) -> Function<'a> {
            let (e, w, b) = self.fns.iter().find(|f| f.0 == entry).expect("a function");
            Function {
                entry: *e,
                insts: (0..w.len())
                    .map(|i| (e + 4 * i as u64, Some(&b[i])))
                    .collect(),
                raw,
            }
        }

        fn entries(&self) -> Vec<u64> {
            self.fns.iter().map(|f| f.0).collect()
        }
    }

    /// The windows of `g` in a program of `g` (at 0x1000) and `others`.
    fn windows_of(g: Vec<u32>, others: &[(u64, Vec<u32>)]) -> Vec<Window> {
        let mut parts = vec![
            (0x1000, g),
            (SAVE, GETENV.to_vec()),
            (RESTORE, SETENV.to_vec()),
            (W, FDIV.to_vec()),
        ];
        parts.extend(others.iter().cloned());
        let p = Prog::new(&parts);
        let raw = |pc: u64| p.word(pc).unwrap_or(0);
        let word = |pc: u64| p.word(pc);
        let tables = BTreeMap::new();
        let shape = |t: u64| super::shape(&word, t);
        let uses: BTreeMap<u64, ArgUse> = p
            .entries()
            .into_iter()
            .map(|e| match super::shape(&word, e) {
                Some(s) => (e, ArgUse::of(s)),
                None => (e, arg_use(&p.func(e, &raw), &tables)),
            })
            .collect();
        let uses = |t: u64| uses.get(&t).cloned();
        let cx = EnvCx {
            shape: &shape,
            uses: &uses,
        };
        windows(&p.func(0x1000, &raw), &tables, &cx)
    }

    /// stp x29, x30, [sp, #-48]!; mov x29, sp; add x0, sp, #16; bl save.
    fn prologue() -> Vec<u32> {
        vec![0xa9bd_7bfd, 0x9100_03fd, add_sp(0, 16), bl(0x100c, SAVE)]
    }

    /// The tail from `at`: add x0, sp, #16; bl restore; ldp x29, x30,
    /// [sp], #48; ret.
    fn restore_at(at: u64) -> Vec<u32> {
        vec![add_sp(0, 16), bl(at + 4, RESTORE), 0xa8c3_7bfd, RET]
    }

    fn simple() -> Vec<u32> {
        let mut g = prologue();
        g.push(bl(0x1010, W));
        g.extend(restore_at(0x1014));
        g
    }

    #[test]
    fn the_shapes_of_fegetenv_and_fesetenv() {
        let p = Prog::new(&[
            (SAVE, GETENV.to_vec()),
            (RESTORE, SETENV.to_vec()),
            (0x4000, READER.to_vec()),
            (0x5000, vec![0xd53b_4421, 0xf900_0001, RET]),
        ]);
        let word = |pc: u64| p.word(pc);
        assert_eq!(shape(&word, SAVE), Some(Shape::Save));
        assert_eq!(shape(&word, RESTORE), Some(Shape::Restore));
        assert_eq!(shape(&word, 0x4000), None);
        // mrs x1, fpsr; str x1, [x0]: FPSR at [x0], not [x0 + 4].
        assert_eq!(shape(&word, 0x5000), None);
    }

    #[test]
    fn a_save_restored_from_its_slot_is_a_window() {
        assert_eq!(
            windows_of(simple(), &[]),
            vec![Window {
                save: 0x100c,
                restores: vec![0x1018],
            }]
        );
    }

    #[test]
    fn the_slot_read_elsewhere_is_no_window() {
        // ldr w9, [sp, #20]; str w9, [x19]: the saved FPSR goes to memory.
        let mut g = prologue();
        g.extend([0xb940_17e9, 0xb900_0269]);
        g.extend(restore_at(0x1018));
        assert!(windows_of(g, &[]).is_empty());
    }

    #[test]
    fn the_slot_given_to_another_callee_is_no_window() {
        // add x1, sp, #16; bl reader.
        let mut g = prologue();
        g.extend([add_sp(1, 16), bl(0x1014, 0x4000)]);
        g.extend(restore_at(0x1018));
        assert!(windows_of(g, &[(0x4000, READER.to_vec())]).is_empty());
    }

    #[test]
    fn a_restore_some_path_reaches_without_the_save_is_no_window() {
        // stp; mov x29, sp; cbz x19, 1f; add x0, sp, #16; bl save; 1: add
        // x0, sp, #16; bl restore; ldp; ret.
        let mut g = vec![0xa9bd_7bfd, 0x9100_03fd, 0xb400_0073, add_sp(0, 16)];
        g.push(bl(0x1010, SAVE));
        g.extend(restore_at(0x1014));
        assert!(windows_of(g, &[]).is_empty());
    }

    /// The window of the function at 0x1000 with a copy: ldr x8, [sp, #16];
    /// add x0, sp, #32; str x8, [sp, #32]; and w8, w8, #0xfeffffff; str w8,
    /// [sp, #32]; bl restore (the copy); add x1, sp, #32; bl `callee`
    /// (0x4000); then restores from the slot.
    fn with_copy(callee: &[u32]) -> Vec<Window> {
        let mut g = prologue();
        g.extend([
            0xf940_0be8,
            add_sp(0, 32),
            0xf900_13e8,
            0x1207_7908,
            0xb900_23e8,
            bl(0x1024, RESTORE),
            add_sp(1, 32),
            bl(0x102c, 0x4000),
            // ldr w9, [sp, #32]; str w9, [x19]: the callee's result.
            0xb940_23e9,
            0xb900_0269,
        ]);
        g.extend(restore_at(0x1038));
        windows_of(g, &[(0x4000, callee.to_vec())])
    }

    #[test]
    fn a_copy_restored_first_and_a_callee_that_only_writes_it() {
        assert_eq!(
            with_copy(&WRONLY),
            vec![Window {
                save: 0x100c,
                restores: vec![0x1024, 0x103c],
            }]
        );
    }

    #[test]
    fn a_copy_given_as_an_indirect_result_keeps_the_window() {
        // The copy's address in x8 for code the analysis cannot see
        // (assumption 3: it writes the result before it reads it), and the
        // slot's address moved through x19 (orr x19, xzr, x0) to the
        // restore.
        let mut g = prologue();
        g.extend([
            0xf940_0be8,
            add_sp(0, 32),
            0xf900_13e8,
            0x1207_7908,
            0xb900_23e8,
            bl(0x1024, RESTORE),
            add_sp(8, 32),
            0xd63f_0120, // blr x9
            add_sp(0, 16),
            0xaa00_03f3, // mov x19, x0
            0xaa13_03e0, // mov x0, x19
            bl(0x103c, RESTORE),
            0xa8c3_7bfd,
            RET,
        ]);
        assert_eq!(
            windows_of(g, &[]),
            vec![Window {
                save: 0x100c,
                restores: vec![0x1024, 0x103c],
            }]
        );
    }

    #[test]
    fn a_copy_given_as_an_argument_to_unknown_code_is_no_window() {
        let mut g = prologue();
        g.extend([
            0xf940_0be8,
            add_sp(0, 32),
            0xf900_13e8,
            0x1207_7908,
            0xb900_23e8,
            bl(0x1024, RESTORE),
            add_sp(0, 32),
            0xd63f_0120, // blr x9
        ]);
        g.extend(restore_at(0x1030));
        assert!(windows_of(g, &[]).is_empty());
    }

    #[test]
    fn a_copy_given_to_a_callee_that_reads_it_is_no_window() {
        assert!(with_copy(&READER).is_empty());
    }

    #[test]
    fn a_call_in_the_window_that_may_unwind_keeps_the_window() {
        // blr x8 in the window: code the analysis cannot see, which may
        // throw. The rule does not depend on it returning: when it unwinds,
        // the saved word dies with the frame (assumption 3), and a read in
        // that code has a region of its own.
        let mut g = prologue();
        g.push(0xd63f_0100);
        g.extend(restore_at(0x1014));
        assert_eq!(
            windows_of(g, &[]),
            vec![Window {
                save: 0x100c,
                restores: vec![0x1018],
            }]
        );
    }

    /// The region decision for a program: E (0x4000, a thread start) clears
    /// FPSR, divides by zero in D (0x2400), calls `g` (0x1000, escaped),
    /// reads FPSR and returns. `env` turns the rule on.
    fn decide_with(g: Vec<u32>, env: bool) -> region::Decision {
        let e = vec![
            0xd51b_443f,
            bl(0x4004, 0x2400),
            bl(0x4008, 0x1000),
            0xd53b_4422,
            RET,
        ];
        let p = Prog::new(&[
            (0x1000, g),
            (SAVE, GETENV.to_vec()),
            (RESTORE, SETENV.to_vec()),
            (W, FDIV.to_vec()),
            (0x2400, FDIV.to_vec()),
            (0x4000, e),
        ]);
        let raw = |pc: u64| p.word(pc).unwrap_or(0);
        let word = |pc: u64| p.word(pc);
        let tables = BTreeMap::new();
        let shape = |t: u64| super::shape(&word, t);
        let uses = |t: u64| super::shape(&word, t).map(ArgUse::of);
        let ecx = EnvCx {
            shape: &shape,
            uses: &uses,
        };
        let entries = p.entries();
        let is_entry = |a: u64| entries.contains(&a);
        let resolved = |_: u64| None;
        let resume_point = |_: u64| false;
        let cx = Context {
            is_entry: &is_entry,
            resolved: &resolved,
            resume_point: &resume_point,
            start: None,
            env: env.then_some(&ecx),
            pads: &|_| Vec::new(),
        };
        let reads = |e: u64| match e {
            0x4000 => BTreeSet::from([0x400c]),
            SAVE => BTreeSet::from([SAVE + 4]),
            _ => BTreeSet::new(),
        };
        let fns = entries
            .iter()
            .map(|&e| summarize(&p.func(e, &raw), &tables, &reads(e), &cx))
            .collect();
        region::decide(&region::Program {
            fns,
            escaped: BTreeSet::from([0x1000]),
            starts: BTreeSet::new(),
        })
    }

    #[test]
    fn the_flags_before_a_save_reach_a_read_after_its_restore() {
        let d = decide_with(simple(), true);
        assert!(!d.program_wide(), "{d:?}");
        let read = d
            .regions
            .iter()
            .find(|r| r.func == 0x4000)
            .expect("E's read");
        // D's flags, before the save, reach the read; W's, inside the
        // window, are overwritten by the restore.
        assert_eq!(read.fp, BTreeSet::from([0x2400]));
        let save = d.regions.iter().find(|r| r.func == SAVE).expect("the save");
        assert!(save.unbounded.is_none() && save.fp.is_empty(), "{save:?}");
        assert!(!d.flagged.contains_key(&W));
    }

    #[test]
    fn without_the_rule_the_save_climbs_into_unknown_callers() {
        let d = decide_with(simple(), false);
        assert!(d.program_wide());
        let save = d.regions.iter().find(|r| r.func == SAVE).expect("the save");
        assert!(save.unbounded.is_some(), "{save:?}");
    }

    #[test]
    fn a_path_that_skips_the_restore_keeps_the_window_fp_in_the_region() {
        // stp; mov x29, sp; add x0, sp, #16; bl save; bl W; cbz x19, 1f;
        // add x0, sp, #16; bl restore; 1: ldp; ret.
        let mut g = prologue();
        g.extend([bl(0x1010, W), 0xb400_0073]);
        g.extend(restore_at(0x1018));
        let d = decide_with(g, true);
        assert!(!d.program_wide(), "{d:?}");
        let read = d
            .regions
            .iter()
            .find(|r| r.func == 0x4000)
            .expect("E's read");
        assert_eq!(read.fp, BTreeSet::from([W, 0x2400]));
    }
}
