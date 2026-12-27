//! One lifted block run on abstract values: the slots, the frame's stack
//! bytes and the RAM bytes the path wrote, with every other memory access
//! answered by the discovery through [`Mem`].

use std::collections::BTreeMap;

use relift_ir::{Block, Endian, ExtKind, Flow, Next, Op, Value};

use crate::arch::Arch;
use crate::sym::{Ex, Expr, Facts, LOAD, Node, Sym};
use crate::val::{self, Val};

/// A byte the path knows: on the frame's stack or at a RAM address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Loc {
    Sp(u32),
    Abs(u32),
}

/// The most RAM bytes a path keeps; past it they are forgotten.
const ABS_MAX: usize = 64;

/// The abstract state at an address of a frame.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    pub regs: Vec<Val>,
    pub mem: BTreeMap<Loc, Val>,
    /// The expressions and branch conditions of the path.
    pub facts: Facts,
}

impl State {
    /// The least state both may be; `widen` drops sets that differ.
    pub fn meet(&self, o: &State, widen: bool) -> State {
        let regs = self
            .regs
            .iter()
            .zip(&o.regs)
            .map(|(a, b)| {
                if a == b {
                    a.clone()
                } else if widen {
                    val::widen(a, b)
                } else {
                    a.join(b)
                }
            })
            .collect();
        let mem = self
            .mem
            .iter()
            .filter(|(k, v)| o.mem.get(k) == Some(v))
            .map(|(k, v)| (*k, v.clone()))
            .collect();
        State {
            regs,
            mem,
            facts: self.facts.meet(&o.facts),
        }
    }
}

/// Where a block goes.
#[derive(Clone, Debug)]
pub enum Exit {
    To(u64),
    Select { taken: u64, not_taken: u64 },
    Dyn(Val),
}

/// Why a path ends inside a block.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Stop {
    /// An exception site whose condition holds: the instruction faults.
    Fault(u32),
    /// The CPU stops with every interrupt masked.
    Stopped,
    /// The CPU halts (a double bus fault).
    Halted,
    /// A branch to itself with nothing else to do.
    Loop,
    /// An exception that does not come back to the instruction after.
    Exception,
}

impl Stop {
    /// The stop's name in the report.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Stop::Fault(_) => "fault",
            Stop::Stopped => "stop-masked",
            Stop::Halted => "halted",
            Stop::Loop => "halt-loop",
            Stop::Exception => "exception",
        }
    }
}

/// The run of one block.
pub struct Done {
    pub state: State,
    pub exit: Exit,
    pub flow: Flow,
    pub stop: Option<Stop>,
    /// The expression of a conditional exit's condition.
    pub cond: Option<Ex>,
    /// The expression of a computed exit's target.
    pub target: Option<Ex>,
}

/// Memory the path does not know itself.
pub trait Mem {
    fn seed(&mut self, _index: usize, _source: u8) {}
    fn load(&mut self, addr: &Val, size: u8) -> Val;
    fn store(&mut self, addr: &Val, size: u8, v: &Val);
}

fn width_of(block: &Block, v: Value) -> u32 {
    block.width_of(v).map_or(8, relift_ir::Width::bits)
}

fn bytes_of(v: &Val, n: u32, big: bool, aw: u32) -> Vec<Val> {
    (0..n)
        .map(|i| {
            let sh = if big { 8 * (n - 1 - i) } else { 8 * i };
            val::extract(v, sh as u8, 8, aw)
        })
        .collect()
}

/// The value of bytes in memory order.
pub fn join_bytes_pub(b: &[Val], big: bool, aw: u32) -> Val {
    join_bytes(b, big, aw)
}

fn join_bytes(b: &[Val], big: bool, aw: u32) -> Val {
    let n = b.len() as u32;
    let mut acc: Option<Val> = None;
    let order: Vec<&Val> = if big {
        b.iter().collect()
    } else {
        b.iter().rev().collect()
    };
    for (i, x) in order.into_iter().enumerate() {
        acc = Some(match acc {
            None => x.clone(),
            Some(h) => val::concat(&h, x, 8, 8 * (i as u32 + 1), aw),
        });
    }
    let v = acc.unwrap_or(Val::Top);
    if n * 8 >= aw {
        match v {
            Val::Part(ref x, 0, bits) if u32::from(bits) >= aw => (**x).clone(),
            v => v,
        }
    } else {
        v
    }
}

/// A narrow constant already lives in the value stream. Allocate its
/// expression only when a symbolic user or an escaping fact needs it.
enum Shadow {
    Constant(u32, u16),
    Ready(Option<Ex>),
}

impl Shadow {
    fn read(&mut self) -> Option<Ex> {
        match self {
            Self::Constant(k, w) => {
                let e = Expr::k(u128::from(*k), *w);
                *self = Self::Ready(Some(e.clone()));
                Some(e)
            }
            Self::Ready(e) => e.clone(),
        }
    }
}

/// Runs `block` from `st`.
pub fn run(arch: &dyn Arch, block: &Block, st: &State, mem: &mut dyn Mem) -> Done {
    run_owned(arch, block, st.clone(), mem)
}

pub(crate) fn run_owned(arch: &dyn Arch, block: &Block, out: State, mem: &mut dyn Mem) -> Done {
    transfer::<true>(arch, block, out, mem)
}
/// Mapped transfers consume values but never request symbolic branch or target expressions.
pub(crate) fn transfer<const SYMBOLIC: bool>(
    arch: &dyn Arch,
    block: &Block,
    mut out: State,
    mem: &mut dyn Mem,
) -> Done {
    if !SYMBOLIC
        && let Next::Const(t) = block.exit.next
        && block
            .insts
            .iter()
            .all(|i| matches!(i.op, Op::Tick(_) | Op::Const(_) | Op::Sync))
    {
        return Done {
            state: out,
            exit: Exit::To(t),
            flow: block.exit.flow,
            stop: None,
            cond: None,
            target: None,
        };
    }
    let aw = arch.aw();
    let big = arch.big();
    let aligned = |r: u8| arch.aligned(r);
    let mut vals: Vec<Val> = Vec::with_capacity(block.insts.len());
    let mut idx: Vec<bool> = Vec::with_capacity(block.insts.len());
    let mut origin: Vec<Option<(u16, u8, u32)>> = Vec::with_capacity(block.insts.len());
    let mut writes: Vec<(usize, Val, Option<Ex>)> = Vec::new();
    let mut stop = None;
    let mut sc = Scope {
        arch,
        pc: block.pc,
        facts: std::mem::take(&mut out.facts),
        pins: Vec::new(),
        loads: 0,
    };
    sc.facts.enter(block.pc);
    let mut sh: Vec<Shadow> = Vec::with_capacity(if SYMBOLIC { block.insts.len() } else { 0 });
    for inst in &block.insts {
        let w = inst.width.map_or(8, relift_ir::Width::bits);
        let g = |x: &Value| -> &Val { &vals[x.index()] };
        let mut is_idx = false;
        let v = match &inst.op {
            Op::Const(c) => Val::K(c.get() as u32),
            Op::Get(r) => out.regs[r.index()].clone(),
            Op::Set(r, x) => {
                writes.push((
                    r.index(),
                    g(x).clone(),
                    if SYMBOLIC { sh[x.index()].read() } else { None },
                ));
                Val::Top
            }
            Op::Un(op, x) => val::un(*op, g(x), w),
            Op::Bin(op, x, y) => {
                let same = origin[x.index()].is_some() && origin[x.index()] == origin[y.index()];
                if x == y || same {
                    val::bin_same(*op, g(x), w, aw)
                } else {
                    val::bin(*op, g(x), g(y), w, [idx[x.index()], idx[y.index()]], aw)
                }
            }
            Op::Cmp(op, x, y) => val::cmp(*op, g(x), g(y), width_of(block, *x)),
            Op::Select(c, x, y) => val::select(g(c), g(x), g(y)),
            Op::Ext(kind, x) => {
                let from = width_of(block, *x);
                is_idx = from < aw && w >= aw;
                val::ext(*kind, g(x), from, w, aw)
            }
            Op::Extract(x, lo) => val::extract_with(g(x), *lo, w, aw, &aligned),
            Op::Concat(h, l) => val::concat(g(h), g(l), width_of(block, *l), w, aw),
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                let v = load_at(arch, &out, g(addr), (w / 8) as u8, mem);
                if !arch.isolated_ram() && !matches!(v, Val::Ret(_)) {
                    let n = (w / 8) as u8;
                    let order = *endian == Endian::Big;
                    match g(addr) {
                        Val::Sp(_) | Val::SpIdx(_) => mem.seed(vals.len(), crate::evidence::STACK),
                        Val::K(k)
                            if arch.ram(*k).is_some()
                                && (v.konst()
                                    || cell(arch, g(addr), n, order)
                                        .is_some_and(|key| sc.facts.mem.contains_key(&key))) =>
                        {
                            mem.seed(vals.len(), crate::evidence::RAM)
                        }
                        _ => {}
                    }
                }
                if w <= 8 || (*endian == Endian::Big) == big {
                    v
                } else if w <= 32
                    && let Some(values) = v.elems()
                {
                    Val::of(
                        values
                            .into_iter()
                            .map(|k| k.swap_bytes() >> (32 - w))
                            .collect(),
                    )
                } else {
                    Val::Top
                }
            }
            Op::Store {
                addr,
                value,
                endian,
                ..
            }
            | Op::IoStore {
                addr,
                value,
                endian,
                ..
            } => {
                let a = g(addr).clone();
                let x = g(value).clone();
                let n = width_of(block, *value) / 8;
                store(arch, &mut out, &a, n as u8, &x, *endian == Endian::Big, mem);
                sc.facts.mem.clear();
                if SYMBOLIC
                    && let Val::Sp(offset) = a
                    && matches!(inst.op, Op::Store { .. })
                    && let Some(expr) = sh[value.index()].read()
                {
                    sc.facts
                        .mem
                        .insert((Loc::Sp(offset), n as u8, *endian == Endian::Big), expr);
                }
                Val::Top
            }
            Op::AtomicRmw { .. } | Op::StoreExclusive { .. } | Op::CompareSwap { .. } => {
                sc.facts.mem.clear();
                out.mem.clear();
                Val::Top
            }
            Op::Guard(c, code) => {
                if g(c) == &Val::K(1) && stop.is_none() {
                    stop = Some(Stop::Fault(*code));
                }
                Val::Top
            }
            Op::Intrinsic(call) if SYMBOLIC => {
                let args: Vec<Val> = call.args.iter().map(|x| g(x).clone()).collect();
                if arch.halts(call.name, &args) && stop.is_none() {
                    stop = Some(Stop::Stopped);
                }
                sc.facts.mem.clear();
                Val::Top
            }
            _ => Val::Top,
        };
        if SYMBOLIC {
            let e = match v {
                Val::K(k) if w <= 32 => Shadow::Constant(k, w as u16),
                _ => Shadow::Ready(sc.shadow(&inst.op, w, &v, &vals, &mut sh)),
            };
            sh.push(e);
        }
        origin.push(match &inst.op {
            Op::Get(r) => Some((r.0, 0, w)),
            Op::Extract(x, lo) => origin[x.index()].map(|(r, l, _)| (r, l + lo, w)),
            _ => None,
        });
        vals.push(v);
        idx.push(is_idx || matches!(&inst.op, Op::Ext(ExtKind::Sign | ExtKind::Zero, _)));
    }
    let mut facts = sc.facts;
    for (r, e) in sc.pins {
        facts.regs.entry(r).or_insert(e);
    }
    for (r, v, e) in writes {
        out.regs[r] = v;
        match e {
            Some(e) => facts.regs.insert(r as u16, e),
            None => facts.regs.remove(&(r as u16)),
        };
    }
    out.facts = facts;
    let mut cond_ex = None;
    let mut target = None;
    let exit = match block.exit.next {
        Next::Const(n) => Exit::To(n),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match &vals[cond.index()] {
            Val::K(1) => Exit::To(taken),
            Val::K(_) => Exit::To(not_taken),
            _ => {
                if SYMBOLIC {
                    cond_ex = sh[cond.index()].read();
                }
                Exit::Select { taken, not_taken }
            }
        },
        Next::Dynamic(x) => match &vals[x.index()] {
            Val::K(n) => Exit::To(u64::from(*n)),
            v => {
                if SYMBOLIC {
                    target = sh[x.index()].read();
                }
                Exit::Dyn(v.clone())
            }
        },
    };
    Done {
        state: out,
        exit,
        flow: block.exit.flow,
        stop,
        cond: cond_ex,
        target,
    }
}

/// A cell is reusable only when every byte has the same canonical location.
fn cell(arch: &dyn Arch, a: &Val, n: u8, big: bool) -> Option<(Loc, u8, bool)> {
    let Val::K(k) = a else {
        return None;
    };
    let start = arch.ram(*k)?;
    for i in 1..u32::from(n) {
        if arch.ram(k.checked_add(i)?)? != start.checked_add(i)? {
            return None;
        }
    }
    Some((Loc::Abs(start), n, big))
}

/// The path's facts while one block runs.
struct Scope<'a> {
    arch: &'a dyn Arch,
    pc: u64,
    facts: Facts,
    pins: Vec<(u16, Ex)>,
    loads: u32,
}

impl Scope<'_> {
    /// The expression of one IR operation over the path's symbols.
    fn shadow(&mut self, op: &Op, w: u32, v: &Val, vals: &[Val], sh: &mut [Shadow]) -> Option<Ex> {
        let wq = w as u16;
        let mut s = |x: &Value| sh[x.index()].read();
        match op {
            Op::Const(c) => Some(Expr::k(c.get(), wq)),
            Op::Get(r) => {
                if let Some(f) = self.facts.regs.get(&r.0) {
                    return Some(f.clone());
                }
                let e = Expr::sym(
                    Sym {
                        pc: self.pc,
                        n: u32::from(r.0),
                    },
                    wq,
                );
                self.pins.push((r.0, e.clone()));
                Some(e)
            }
            Op::Un(o, x) => Expr::mk(Node::Un(*o, s(x)?), wq),
            Op::Bin(o, x, y) => Expr::mk(Node::Bin(*o, s(x)?, s(y)?), wq),
            Op::Cmp(o, x, y) => Expr::mk(Node::Cmp(*o, s(x)?, s(y)?), 1),
            Op::Select(c, x, y) => Expr::mk(Node::Sel(s(c)?, s(x)?, s(y)?), wq),
            Op::Ext(k, x) => Expr::mk(Node::Ext(*k, s(x)?), wq),
            Op::Extract(x, lo) => Expr::mk(Node::Extract(s(x)?, *lo), wq),
            Op::Concat(h, l) => Expr::mk(Node::Concat(s(h)?, s(l)?), wq),
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                let n = (w / 8) as u8;
                let a = &vals[addr.index()];
                if let Val::Sp(offset) = a
                    && matches!(op, Op::Load { .. })
                    && let Some(expr) =
                        self.facts
                            .mem
                            .get(&(Loc::Sp(*offset), n, *endian == Endian::Big))
                {
                    return Some(expr.clone());
                }
                if let Some(key) = cell(self.arch, a, n, *endian == Endian::Big) {
                    if let Some(f) = self.facts.mem.get(&key) {
                        return Some(f.clone());
                    }
                    let e = Expr::sym(
                        Sym {
                            pc: self.pc,
                            n: LOAD + self.loads,
                        },
                        wq,
                    );
                    self.loads += 1;
                    self.facts.mem.insert(key, e.clone());
                    return Some(e);
                }
                let x = s(addr)?;
                if x.syms().is_empty() || (w == 8 && !matches!(v, Val::Tab(_))) {
                    let e = Expr::sym(
                        Sym {
                            pc: self.pc,
                            n: LOAD + self.loads,
                        },
                        wq,
                    );
                    self.loads += 1;
                    return Some(e);
                }
                Expr::mk(Node::Load(x, n, *endian == Endian::Big), wq)
            }
            _ => None,
        }
    }
}

fn stack_off(a: &Val) -> Option<u32> {
    match a {
        Val::Sp(o) => Some(*o),
        _ => None,
    }
}

/// The byte the caller left at entry stack plus `o`: a part of the return
/// address or of a stack argument, or unknown below the entry stack.
fn entry_byte(arch: &dyn Arch, o: u32) -> Val {
    let aw = arch.aw();
    let pw = aw / 8;
    if o >= 0x8000 {
        return Val::Top;
    }
    let base = o - o % pw;
    let k = o - base;
    let sh = if arch.big() { 8 * (pw - 1 - k) } else { 8 * k };
    let whole = if base == 0 {
        Val::Ret(0)
    } else {
        Val::Arg(base, pw as u8)
    };
    val::part(&whole, sh as u8, 8, aw)
}

/// The pointer-sized locals the path knows whole from frame offset `x`
/// upward, one after another, joined: the entries of a local array.
fn array_at(arch: &dyn Arch, st: &State, x: u32, n: u8) -> Val {
    let m = val::mask(arch.aw());
    let mut out: Option<Val> = None;
    let mut o = x;
    while (o as i32) < 0 {
        let b: Option<Vec<Val>> = (0..u32::from(n))
            .map(|k| st.mem.get(&Loc::Sp(o.wrapping_add(k) & m)).cloned())
            .collect();
        let Some(b) = b else {
            break;
        };
        let v = join_bytes(&b, arch.big(), arch.aw());
        out = Some(match out {
            None => v,
            Some(p) => p.join(&v),
        });
        o = o.wrapping_add(u32::from(n)) & m;
    }
    out.unwrap_or(Val::Top)
}

/// The value of `n` bytes at `a` on the path of `st`.
pub fn load_at(arch: &dyn Arch, st: &State, a: &Val, n: u8, mem: &mut dyn Mem) -> Val {
    let aw = arch.aw();
    let big = arch.big();
    let m = val::mask(aw);
    if let Val::SpIdx(x) = a {
        if u32::from(n) * 8 != aw {
            return Val::Top;
        }
        let v = array_at(arch, st, *x, n);
        return if v.konst() { v } else { mem.load(a, n) };
    }
    if let Some(o) = stack_off(a) {
        let locs: Vec<Option<&Val>> = (0..u32::from(n))
            .map(|k| st.mem.get(&Loc::Sp(o.wrapping_add(k) & m)))
            .collect();
        if locs.iter().all(Option::is_some) {
            let b: Vec<Val> = locs.into_iter().flatten().cloned().collect();
            return join_bytes(&b, big, aw);
        }
        let straddles = ((o as i32) < 0 && (o.wrapping_add(u32::from(n)) as i32) > 0)
            || (u32::from(n) * 8 < aw && o < 0x8000);
        if locs.iter().any(Option::is_some) || straddles {
            let b: Vec<Val> = locs
                .iter()
                .enumerate()
                .map(|(k, l)| match l {
                    Some(v) => (*v).clone(),
                    None => entry_byte(arch, o.wrapping_add(k as u32) & m),
                })
                .collect();
            return join_bytes(&b, big, aw);
        }
        if o == 0 && u32::from(n) * 8 == aw {
            return Val::Ret(0);
        }
        if (o as i32) >= 0 || (aw == 16 && o < 0x8000) {
            return Val::Arg(o, n);
        }
        return Val::Top;
    }
    if let Val::K(k) = a
        && let Some(c) = arch.ram(*k)
    {
        let locs: Vec<Option<&Val>> = (0..u32::from(n))
            .map(|i| {
                arch.ram(k.wrapping_add(i))
                    .and_then(|x| st.mem.get(&Loc::Abs(x)))
            })
            .collect();
        if locs.iter().all(Option::is_some) {
            let b: Vec<Val> = locs.into_iter().flatten().cloned().collect();
            return join_bytes(&b, big, aw);
        }
        let _ = c;
    }
    mem.load(a, n)
}

fn store(arch: &dyn Arch, st: &mut State, a: &Val, n: u8, v: &Val, big: bool, mem: &mut dyn Mem) {
    let aw = arch.aw();
    let m = val::mask(aw);
    let b = bytes_of(v, u32::from(n), big, aw);
    if let Some(o) = stack_off(a) {
        for (k, x) in b.into_iter().enumerate() {
            st.mem.insert(Loc::Sp(o.wrapping_add(k as u32) & m), x);
        }
        return;
    }
    if let Val::SpIdx(x) = a {
        let nb = u32::from(n);
        for (l, cur) in &mut st.mem {
            if let Loc::Sp(o) = l
                && (*o as i32) >= (*x as i32)
                && (*o as i32) < 0
            {
                let k = o.wrapping_sub(*x) % nb;
                *cur = cur.join(&b[k as usize]);
            }
        }
        return;
    }
    match a {
        Val::K(k) if arch.ram(*k).is_some() => {
            for (i, x) in b.into_iter().enumerate() {
                if let Some(c) = arch.ram(k.wrapping_add(i as u32)) {
                    st.mem.insert(Loc::Abs(c), x);
                }
            }
            let abs = st.mem.keys().filter(|l| matches!(l, Loc::Abs(_))).count();
            if abs > ABS_MAX {
                st.mem.retain(|l, _| matches!(l, Loc::Sp(_)));
            }
        }
        Val::K(_) => {}
        _ => st.mem.retain(|l, _| matches!(l, Loc::Sp(_))),
    }
    mem.store(a, n, v);
}
