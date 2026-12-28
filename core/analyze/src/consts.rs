//! Code addresses the code computes: a forward constant propagation over
//! each straight-line run of a function, in address order.
//!
//! A run restarts (forgetting every register) at a branch target and after a
//! call or a trap. A value counts as a code address when a register write, a
//! store or a computed jump carries a known constant that lands in code and
//! is granule aligned, except the return address a call writes.
//! Page-aligned values are skipped: a page base on its
//! own (the first half of a PC-relative pair) is not a target, and real
//! functions rarely start on a page boundary.

use std::collections::{BTreeMap, BTreeSet, HashMap};

use relift_guest::Module;
use relift_ir::{BinOp, Block, Endian, ExtKind, Flow, IoKind, Next, Op, Reg, Value};

use crate::Insn;

/// Whether `x` and `y` of `b` are the same value: one value, or reads of
/// one register with no write of it between them, through the same
/// extracts and extensions (x86's `xor ebx, ebx` reads rbx twice).
pub(crate) fn same(b: &Block, x: Value, y: Value) -> bool {
    if x == y {
        return true;
    }
    let (ix, iy) = (&b.insts[x.index()], &b.insts[y.index()]);
    if ix.width != iy.width {
        return false;
    }
    match (&ix.op, &iy.op) {
        (Op::Get(r), Op::Get(s)) if r == s => {
            let (lo, hi) = (x.index().min(y.index()), x.index().max(y.index()));
            !b.insts[lo..hi]
                .iter()
                .any(|i| matches!(i.op, Op::Set(w, _) if w == *r))
        }
        (Op::Extract(a, l), Op::Extract(c, m)) => l == m && same(b, *a, *c),
        (Op::Ext(k, a), Op::Ext(j, c)) => k == j && same(b, *a, *c),
        _ => false,
    }
}

/// Fold the prefix needed by a shift count or its zero-count guard.
pub(super) fn fold_to(
    b: &Block,
    regs: &HashMap<Reg, u128>,
    folded: &mut Vec<Option<u128>>,
    value: Value,
) -> Option<u128> {
    while folded.len() <= value.index() {
        let i = folded.len();
        let get = |v: Value| folded[v.index()];
        let inst = &b.insts[i];
        let eval = || match inst.op {
            Op::Bin(op, x, y) => Some(relift_ir::interp::eval_bin(
                op,
                get(x)?,
                get(y)?,
                inst.width?,
            )),
            Op::Cmp(op, x, y) => {
                Some(relift_ir::interp::eval_cmp(op, get(x)?, get(y)?, b.width_of(x)?) as u128)
            }
            Op::Un(op, x) => Some(relift_ir::interp::eval_un(op, get(x)?, inst.width?)),
            Op::Get(r)
                if b.insts[..i]
                    .iter()
                    .any(|inst| matches!(inst.op,Op::Set(w,_) if w==r)) =>
            {
                None
            }
            _ => eval(b, folded, regs, i),
        };
        folded.push(eval());
    }
    folded[value.index()]
}

/// The value of `v` given the known values of earlier ones.
fn eval(b: &Block, vals: &[Option<u128>], known: &HashMap<Reg, u128>, i: usize) -> Option<u128> {
    let inst = &b.insts[i];
    let w = inst.width?;
    let get = |v: Value| vals.get(v.index()).copied().flatten();
    let wv = |v: Value| b.width_of(v).map(|x| x.bits()).unwrap_or(0);
    let r = match &inst.op {
        Op::Const(c) => c.get(),
        Op::Get(r) => *known.get(r)?,
        Op::Bin(BinOp::Xor | BinOp::Sub, x, y) if get(*x).is_none() && same(b, *x, *y) => 0,
        Op::Bin(op, x, y) => {
            let (x, y) = (get(*x)?, get(*y)?);
            match op {
                BinOp::Add => x.wrapping_add(y),
                BinOp::Sub => x.wrapping_sub(y),
                BinOp::And => x & y,
                BinOp::Or => x | y,
                BinOp::Xor => x ^ y,
                BinOp::Shl => x.checked_shl(u32::try_from(y).ok()?).unwrap_or(0),
                BinOp::LShr => x.checked_shr(u32::try_from(y).ok()?).unwrap_or(0),
                _ => return None,
            }
        }
        Op::Ext(ExtKind::Zero, x) => get(*x)?,
        Op::Ext(ExtKind::Sign, x) => {
            let (v, from) = (get(*x)?, wv(*x));
            if from == 0 || from >= 128 {
                v
            } else {
                (((v << (128 - from)) as i128) >> (128 - from)) as u128
            }
        }
        Op::Extract(x, lo) => get(*x)? >> lo,
        Op::Concat(h, l) => (get(*h)? << wv(*l)) | get(*l)?,
        Op::Select(c, x, y) => {
            if get(*c)? != 0 {
                get(*x)?
            } else {
                get(*y)?
            }
        }
        _ => return None,
    };
    Some(r & w.mask())
}

/// Code addresses computed in `insts`. A call's own return address is not
/// one, and neither is the address a call to the next instruction stores
/// (x86's `call 1f; 1: pop reg`, which reads the program counter): it is
/// data the code pops, and an entry there would cut the function at the
/// very instruction that needs what comes before it. For the same reason an
/// instruction that sets a register to its own address is reading the
/// program counter, not naming a function: arm64e's jump tables take their
/// base that way (`adr x17, .; add x16, x17, x16; br x16`), and an entry at
/// the `adr` would cut the table's load off from its jump. A jump that sets
/// a register to an address it jumps over names data, not code: arm64's
/// `bl .+8` over an inline literal, which start-up code reads through x30.
///
/// A run starting at a branch target, or after a call or trap, begins with
/// the registers `seeds` holds for it (the function's [`in_states`]: one
/// constant on every path in, such as a base set before a loop and kept
/// across its calls), and with none when it holds nothing.
pub(crate) fn code_addresses(
    module: &Module,
    granule: u64,
    insts: &BTreeMap<u64, Insn>,
    bookkeeping: &[Reg],
    seeds: &HashMap<u64, HashMap<Reg, u128>>,
) -> BTreeSet<u64> {
    let mut targets = BTreeSet::new();
    for (&pc, i) in insts {
        if let Insn::Lifted(b) = i {
            let end = pc + u64::from(b.len);
            match b.exit.next {
                Next::Const(t) if t != end => {
                    targets.insert(t);
                }
                Next::Select { taken, .. } => {
                    targets.insert(taken);
                }
                _ => {}
            }
        }
    }
    let is_addr = |v: u128| {
        u64::try_from(v)
            .ok()
            .filter(|a| module.is_code(*a) && a % granule == 0 && a % 0x1000 != 0)
    };
    let mut out = BTreeSet::new();
    let mut known: HashMap<Reg, u128> = HashMap::new();
    let mut prev_end: Option<u64> = None;
    let mut after_call = false;
    for (&pc, i) in insts {
        if prev_end != Some(pc) || targets.contains(&pc) || after_call {
            known = seeds.get(&pc).cloned().unwrap_or_default();
            known.retain(|r, _| !bookkeeping.contains(r));
        }
        let Insn::Lifted(b) = i else {
            prev_end = None;
            continue;
        };
        let ret = match b.exit.flow {
            Flow::Call { ret } => Some(ret),
            _ => None,
        };
        let end = pc + u64::from(b.len);
        let pc_get = matches!((b.exit.flow, b.exit.next), (Flow::Jump, Next::Const(t)) if t == end);
        let skipped = |a: u64| matches!((b.exit.flow, b.exit.next), (Flow::Jump, Next::Const(t)) if (end..t).contains(&a));
        let mut vals = Vec::with_capacity(b.insts.len());
        let mut sets = Vec::new();
        for (n, inst) in b.insts.iter().enumerate() {
            let v = eval(b, &vals, &known, n);
            vals.push(v);
            let get = |x: &Value| vals.get(x.index()).copied().flatten();
            match &inst.op {
                Op::Set(r, x) => {
                    // A bookkeeping register's value is no code address and
                    // is not followed into later reads.
                    let k = if bookkeeping.contains(r) {
                        None
                    } else {
                        get(x)
                    };
                    if let Some(a) = k.and_then(is_addr)
                        && Some(a) != ret
                        && a != pc
                        && !skipped(a)
                    {
                        out.insert(a);
                    }
                    sets.push((*r, k));
                }
                Op::Store { value, .. } => {
                    // A call that pushes its return address (x86) takes no
                    // code address, as one that sets a link register does not.
                    if let Some(a) = get(value).and_then(is_addr)
                        && !(pc_get && a == end)
                        && Some(a) != ret
                    {
                        out.insert(a);
                    }
                }
                _ => {}
            }
        }
        if let Next::Dynamic(v) = b.exit.next
            && let Some(a) = vals[v.index()].and_then(is_addr)
        {
            out.insert(a);
        }
        for (r, k) in sets {
            match k {
                Some(k) => {
                    known.insert(r, k);
                }
                None => {
                    known.remove(&r);
                }
            }
        }
        after_call = matches!(b.exit.flow, Flow::Call { .. } | Flow::Trap(_));
        if after_call {
            known.clear();
        }
        let falls = match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => b.fall_through().is_some_and(|f| f.addr == end),
            (Flow::Call { ret }, _) => ret == end,
            (_, Next::Const(t)) => t == end,
            (_, Next::Select { not_taken, .. }) => not_taken == end,
            (_, Next::Dynamic(_)) => false,
        };
        prev_end = falls.then_some(end);
    }
    out
}

/// Meets `from` into `into`, both the registers known to hold one
/// constant (a missing register is unknown); whether `into` changed.
fn meet(into: &mut HashMap<Reg, u128>, from: &HashMap<Reg, u128>) -> bool {
    let before = into.len();
    into.retain(|r, c| from.get(r) == Some(c));
    into.len() != before
}

/// The registers known to hold one constant when each instruction of the
/// function at `entry` starts, by forward propagation over its control flow.
/// At the entry only the registers of `start` are known (the guest's
/// [`relift_guest::EntryRegs`]), and they hold the same values again after
/// every call or trap; otherwise a call or trap keeps only the `preserved`
/// registers, and a call whose return point is in `dead` (it never returns,
/// [`crate::dead_returns`]) carries nothing there. A computed jump continues at the targets `tables` holds for it.
/// A direct call to code `kept_by` can read keeps only the preserved
/// registers its callee's code proves it gives back ([`crate::keeps`]).
pub(crate) fn in_states(
    insts: &BTreeMap<u64, Insn>,
    tables: &BTreeMap<u64, Vec<u64>>,
    (entry, start): (u64, &[(Reg, u64)]),
    preserved: &[Reg],
    dead: &BTreeSet<u64>,
    kept_by: &dyn Fn(u64) -> Option<Vec<Reg>>,
) -> HashMap<u64, HashMap<Reg, u128>> {
    in_states_ignoring(insts, tables, (entry, start), preserved, dead, kept_by, &[])
}

/// As [`in_states`], never following the registers of `ignored`: their
/// writes and their values at the entry leave them unknown.
pub(crate) fn in_states_ignoring(
    insts: &BTreeMap<u64, Insn>,
    tables: &BTreeMap<u64, Vec<u64>>,
    (entry, start): (u64, &[(Reg, u64)]),
    preserved: &[Reg],
    dead: &BTreeSet<u64>,
    kept_by: &dyn Fn(u64) -> Option<Vec<Reg>>,
    ignored: &[Reg],
) -> HashMap<u64, HashMap<Reg, u128>> {
    let mut ins: HashMap<u64, HashMap<Reg, u128>> = HashMap::new();
    ins.insert(
        entry,
        start
            .iter()
            .filter(|(r, _)| !ignored.contains(r))
            .map(|&(r, v)| (r, u128::from(v)))
            .collect(),
    );
    let mut work = vec![entry];
    let mut steps = 0usize;
    let mut vals = Vec::new();
    while let Some(pc) = work.pop() {
        steps += 1;
        if steps > 200_000 {
            break;
        }
        let Some(Insn::Lifted(b)) = insts.get(&pc) else {
            continue;
        };
        let known = ins.get(&pc).cloned().unwrap_or_default();
        vals.clear();
        for n in 0..b.insts.len() {
            let v = eval(b, &vals, &known, n);
            vals.push(v);
        }
        let mut out = known;
        for inst in &b.insts {
            if let Op::Set(r, x) = &inst.op {
                match if ignored.contains(r) {
                    None
                } else {
                    vals[x.index()]
                } {
                    Some(c) => {
                        out.insert(*r, c);
                    }
                    None => {
                        out.remove(r);
                    }
                }
            }
        }
        let mut succ = Vec::new();
        if matches!(b.exit.flow, Flow::Call { .. } | Flow::Trap(_)) {
            out.retain(|r, _| preserved.contains(r));
        }
        if let (Flow::Call { .. }, Next::Const(t)) = (b.exit.flow, b.exit.next)
            && let Some(kept) = kept_by(t)
        {
            out.retain(|r, _| kept.contains(r));
        }
        if matches!(b.exit.flow, Flow::Call { .. } | Flow::Trap(_)) {
            for &(r, v) in start.iter().filter(|(r, _)| !ignored.contains(r)) {
                out.insert(r, u128::from(v));
            }
        }
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => succ.extend(b.select_targets()),
            (Flow::Call { ret }, _) if dead.contains(&ret) => {}
            (Flow::Call { ret }, _) => succ.push(ret),
            (_, Next::Const(t)) => succ.push(t),
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                succ.push(taken);
                succ.push(not_taken);
            }
            (_, Next::Dynamic(_)) => {
                succ.extend(tables.get(&pc).into_iter().flatten());
                succ.extend(b.select_targets());
            }
        }
        for s in succ {
            if !insts.contains_key(&s) {
                continue;
            }
            match ins.get_mut(&s) {
                None => {
                    ins.insert(s, out.clone());
                    work.push(s);
                }
                Some(e) => {
                    if meet(e, &out) {
                        work.push(s);
                    }
                }
            }
        }
    }
    ins
}

/// Where [`stack_frames`] puts the stack pointer at the function's entry:
/// far from any module, with room below for any frame.
const STACK: u128 = 1 << 61;

/// Constant registers and stack slots when one instruction starts.
#[derive(Clone, Default)]
pub(crate) struct Frame {
    regs: HashMap<Reg, u128>,
    /// By address relative to [`STACK`]-based `sp`, the bytes stored there.
    slots: BTreeMap<u128, Vec<u8>>,
}

fn meet_frame(into: &mut Frame, from: &Frame) -> bool {
    let changed = meet(&mut into.regs, &from.regs);
    let before = into.slots.len();
    into.slots.retain(|a, v| from.slots.get(a) == Some(v));
    changed || into.slots.len() != before
}

/// What [`stack_frames`] knows of a function: by instruction, its constant
/// registers and stack slots, with the stack pointer's value at the entry and
/// how far from it an address still counts as the stack.
#[derive(Default)]
pub(crate) struct Frames {
    pub(crate) at: HashMap<u64, Frame>,
    stack: u128,
    reach: u128,
    mask: u128,
    /// The function's stack pointer is truncated to 32 bits (a 32-bit
    /// guest lifted with wider registers): the stack's low 32 bits count
    /// as the stack too ([`low32`]).
    wrap32: bool,
}

/// Whether `a` is within `reach` of the model stack `stack`, or, for a
/// function whose stack pointer is truncated to 32 bits (`wrap32`), within
/// [`LOW_REACH`] of the stack's low 32 bits.
fn on_stack(a: u128, stack: u128, reach: u128, wrap32: bool) -> bool {
    (reach != 0 && a.abs_diff(stack) < reach) || (wrap32 && a.abs_diff(low32(stack)) < LOW_REACH)
}

/// The model stack's low 32 bits, zero-extended: what a 32-bit guest's
/// address arithmetic leaves of it.
fn low32(stack: u128) -> u128 {
    stack & 0xFFFF_FFFF
}

/// How far from the model stack's low 32 bits an address counts as the
/// stack in a function whose stack pointer is truncated.
const LOW_REACH: u128 = 1 << 24;

impl Frames {
    fn near(&self, a: u128) -> bool {
        on_stack(a, self.stack, self.reach, self.wrap32)
    }

    /// The constant stack slots when `at` starts, by offset from register
    /// `r` wrapping at the stack pointer's width, as a load's address offset
    /// does: `r` must point into the stack there (the stack pointer, or a
    /// frame pointer copied from it, whose slots lie below it).
    pub(crate) fn slots(&self, r: Reg, at: u64) -> BTreeMap<u64, Vec<u8>> {
        let Some(f) = self.at.get(&at) else {
            return BTreeMap::new();
        };
        let Some(&base) = f.regs.get(&r).filter(|v| self.near(**v)) else {
            return BTreeMap::new();
        };
        f.slots
            .iter()
            .filter_map(|(a, v)| {
                let off = u64::try_from(a.wrapping_sub(base) & self.mask).ok()?;
                Some((off, v.clone()))
            })
            .collect()
    }

    /// The registers that point into the stack when `at` starts: the stack pointer and the
    /// frame pointers copied from it.
    pub(crate) fn stack_regs(&self, at: u64) -> BTreeSet<Reg> {
        self.at
            .get(&at)
            .map(|f| {
                f.regs
                    .iter()
                    .filter(|(_, v)| self.near(**v))
                    .map(|(r, _)| *r)
                    .collect()
            })
            .unwrap_or_default()
    }

    /// The registers known constant when `at` starts, leaving out those that
    /// point into the stack: what `pop` loads from a slot a call to the next
    /// instruction stored (x86's `call 1f; 1: pop reg`, the program counter).
    pub(crate) fn regs(&self, at: u64) -> HashMap<Reg, u128> {
        self.at
            .get(&at)
            .map(|f| {
                f.regs
                    .iter()
                    .filter(|(_, v)| !self.near(**v))
                    .map(|(r, v)| (*r, *v))
                    .collect()
            })
            .unwrap_or_default()
    }
}

/// The constant stack slots of the function at `entry` when each
/// instruction starts: by forward propagation, as [`in_states`], with the
/// stack pointer `sp` known relative to its value at the entry, every store
/// to a known stack address recorded (a constant value) or forgetting what
/// it overlaps, and loads from a recorded slot giving its value. By
/// address, a slot's offset from `sp` at that instruction and its bytes.
/// Calls keep the slots, and stores through a register not known to point
/// at the stack are not seen, so callers use the values only where a wrong
/// one is caught (jump table targets must be code). Unlike
/// [`frame_slots`], a slot reused for other values counts where the paths
/// that reach the instruction all stored the same one.
pub(crate) fn stack_frames(
    insts: &BTreeMap<u64, Insn>,
    tables: &BTreeMap<u64, Vec<u64>>,
    entry: u64,
    preserved: &[Reg],
    dead: &BTreeSet<u64>,
    (sp, address_bits): (Reg, u32),
    kept_by: &dyn Fn(u64) -> Option<Vec<Reg>>,
) -> Frames {
    // The stack pointer holds an address: in a register wider than the
    // CPU's addresses its values wrap at the address width.
    let bits = insts
        .get(&entry)
        .and_then(|i| match i {
            Insn::Lifted(b) => Some(b.regs.width(sp).bits()),
            Insn::Failed(_) => None,
        })
        .unwrap_or(64)
        .min(address_bits)
        .clamp(8, 64);
    let (stack, reach): (u128, u128) = if bits >= 64 {
        // Low 32 bits 0xE0000000, so a 32-bit guest's truncation of a
        // stack address below it does not wrap around 2^32.
        (STACK | 0xE000_0000, 1 << 32)
    } else {
        let top = (1u128 << bits) - 1;
        (top - (top >> 3), 1 << (bits - 8))
    };
    let mut wrap32 = false;
    let mut ins: HashMap<u64, Frame> = HashMap::new();
    let mut start = Frame::default();
    start.regs.insert(sp, stack);
    ins.insert(entry, start);
    let mut work = BTreeSet::from([entry]);
    let mut steps = 0usize;
    let mut vals: Vec<Option<u128>> = Vec::new();
    while let Some(pc) = work.pop_first() {
        steps += 1;
        if steps > 200_000 {
            break;
        }
        let Some(Insn::Lifted(b)) = insts.get(&pc) else {
            continue;
        };
        let mut out = ins.get(&pc).cloned().unwrap_or_default();
        let known = out.regs.clone();
        vals.clear();
        for n in 0..b.insts.len() {
            let mut v = eval(b, &vals, &known, n);
            match &b.insts[n].op {
                // An I/O access the address map classifies (kind Any) is
                // plain memory only where its address is proven on the
                // model stack; anywhere else it may reach a device and is
                // never read or recorded as a slot.
                Op::Load { addr, .. }
                | Op::IoLoad {
                    addr,
                    kind: IoKind::Any,
                    ..
                } => {
                    let size = b.insts[n].width.map_or(0, |w| w.bits() / 8) as usize;
                    v = vals[addr.index()]
                        .filter(|a| on_stack(*a, stack, reach, wrap32))
                        .and_then(|a| out.slots.get(&a))
                        .filter(|s| s.len() == size && size <= 16)
                        .map(|s| {
                            let mut le = [0u8; 16];
                            le[..size].copy_from_slice(s);
                            u128::from_le_bytes(le)
                        });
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
                    kind: IoKind::Any,
                } => {
                    if let Some(a) =
                        vals[addr.index()].filter(|a| on_stack(*a, stack, reach, wrap32))
                    {
                        let size = b.width_of(*value).map_or(0, |w| w.bits() / 8) as u128;
                        let end = a.wrapping_add(size);
                        let lo = a.saturating_sub(16);
                        let hit: Vec<u128> = out
                            .slots
                            .range(lo..end)
                            .filter(|(o, v)| o.wrapping_add(v.len() as u128) > a)
                            .map(|(o, _)| *o)
                            .collect();
                        for o in hit {
                            out.slots.remove(&o);
                        }
                        if let Some(c) = vals[value.index()].filter(|_| size > 0 && size <= 16) {
                            let mut bytes = c.to_le_bytes()[..size as usize].to_vec();
                            if *endian == Endian::Big {
                                bytes.reverse();
                            }
                            out.slots.insert(a, bytes);
                        }
                    }
                }
                _ => {}
            }
            vals.push(v);
        }
        for inst in &b.insts {
            if let Op::Set(r, x) = &inst.op {
                match vals[x.index()] {
                    Some(c) => {
                        // A stack pointer that was on the full-width stack
                        // and is now on its low 32 bits was truncated.
                        if *r == sp
                            && !wrap32
                            && out
                                .regs
                                .get(&sp)
                                .is_some_and(|&o| on_stack(o, stack, reach, false))
                            && !on_stack(c, stack, reach, false)
                            && on_stack(c, stack, reach, true)
                        {
                            wrap32 = true;
                        }
                        out.regs.insert(*r, c);
                    }
                    None => {
                        out.regs.remove(r);
                    }
                }
            }
        }
        if matches!(b.exit.flow, Flow::Call { .. } | Flow::Trap(_)) {
            out.regs.retain(|r, _| preserved.contains(r));
        }
        if let (Flow::Call { .. }, Next::Const(t)) = (b.exit.flow, b.exit.next)
            && let Some(kept) = kept_by(t)
        {
            out.regs.retain(|r, _| kept.contains(r));
        }
        let succ: Vec<u64> = match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => b.select_targets(),
            (Flow::Call { ret }, _) if dead.contains(&ret) => Vec::new(),
            (Flow::Call { ret }, _) => vec![ret],
            (_, Next::Dynamic(_)) => {
                let mut t = tables.get(&pc).cloned().unwrap_or_default();
                t.extend(b.select_targets());
                t
            }
            (_, Next::Const(t)) => vec![t],
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => vec![taken, not_taken],
        };
        for s in succ {
            if !insts.contains_key(&s) {
                continue;
            }
            match ins.get_mut(&s) {
                None => {
                    ins.insert(s, out.clone());
                    work.insert(s);
                }
                Some(e) => {
                    if meet_frame(e, &out) {
                        work.insert(s);
                    }
                }
            }
        }
    }
    Frames {
        at: ins,
        stack,
        reach,
        wrap32,
        mask: if bits >= 64 {
            u128::from(u64::MAX)
        } else {
            (1 << bits) - 1
        },
    }
}

/// The register and constant offset that make up address `v`: a register
/// read, plus or minus a constant.
pub(crate) fn base_offset(b: &Block, v: Value) -> Option<(Reg, u64)> {
    match &b.insts[v.index()].op {
        Op::Get(r) => Some((*r, 0)),
        Op::Bin(op @ (BinOp::Add | BinOp::Sub), x, y) => {
            let (r, off) = base_offset(b, *x)?;
            let Op::Const(c) = &b.insts[y.index()].op else {
                return None;
            };
            let c = u64::try_from(c.get() & u128::from(u64::MAX)).ok()?;
            Some((
                r,
                if *op == BinOp::Add {
                    off.wrapping_add(c)
                } else {
                    off.wrapping_sub(c)
                },
            ))
        }
        Op::Ext(_, x) | Op::Extract(x, 0) => base_offset(b, *x),
        _ => None,
    }
}

/// The frame slots of `base` that hold one constant: by offset from
/// `base`, the bytes stored there. A slot counts when every store
/// in the function at `base` plus that offset writes the same constant
/// (the compiler spilling a table address it computed once) and no other
/// such store overlaps it. `base` must be set at most once in the function
/// other than by a load (the frame pointer set in the prologue; the
/// epilogue's restore loads it), else nothing counts.
/// Stores through another register are not seen: a slot they reach would
/// read wrong, so callers use the values only where a wrong one is caught
/// (jump table targets must be code).
pub(crate) fn frame_slots(
    insts: &BTreeMap<u64, Insn>,
    states: &HashMap<u64, HashMap<Reg, u128>>,
    base: Reg,
) -> BTreeMap<u64, Vec<u8>> {
    let mut writes = 0;
    let mut slots: BTreeMap<u64, Option<Vec<u8>>> = BTreeMap::new();
    let mut vals = Vec::new();
    for (pc, i) in insts {
        let Insn::Lifted(b) = i else {
            continue;
        };
        let known = states.get(pc).cloned().unwrap_or_default();
        vals.clear();
        for n in 0..b.insts.len() {
            let v = eval(b, &vals, &known, n);
            vals.push(v);
        }
        for inst in &b.insts {
            match &inst.op {
                Op::Set(r, x)
                    if *r == base && !matches!(b.insts[x.index()].op, Op::Load { .. }) =>
                {
                    writes += 1
                }
                Op::Store {
                    addr,
                    value,
                    endian,
                    ..
                } => {
                    let Some((r, off)) = base_offset(b, *addr) else {
                        continue;
                    };
                    if r != base {
                        continue;
                    }
                    let size = b.width_of(*value).map_or(0, |w| w.bits() / 8) as usize;
                    let new = vals[value.index()].filter(|_| size > 0).map(|c| {
                        let le = c.to_le_bytes();
                        let mut v = le[..size.min(16)].to_vec();
                        if *endian == Endian::Big {
                            v.reverse();
                        }
                        v
                    });
                    match slots.get(&off) {
                        Some(old) if old.as_ref() != new.as_ref() => {
                            slots.insert(off, None);
                        }
                        Some(_) => {}
                        None => {
                            slots.insert(off, new);
                        }
                    }
                }
                _ => {}
            }
        }
    }
    if writes > 1 {
        return BTreeMap::new();
    }
    let spans: Vec<(u64, u64)> = slots
        .iter()
        .map(|(&off, s)| (off, s.as_ref().map_or(1, |v| v.len() as u64)))
        .collect();
    let overlaps = |off: u64, n: u64| {
        spans
            .iter()
            .any(|&(o, m)| o != off && o < off.wrapping_add(n) && off < o.wrapping_add(m))
    };
    slots
        .into_iter()
        .filter_map(|(off, s)| {
            s.filter(|v| !overlaps(off, v.len() as u64))
                .map(|v| (off, v))
        })
        .collect()
}
