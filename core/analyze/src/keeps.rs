//! Which registers a called function gives back unchanged, proven from its
//! own code rather than taken from the calling convention: on every path
//! from its entry to a return, each such register is never written, or is
//! saved to a stack slot and loaded back from it, and the stack pointer is
//! back where it was (the return pops the return address).
//!
//! The walk evaluates each lifted instruction over symbols: a register's
//! value at the entry plus a constant, or a constant, or unknown. Stack
//! slots are named by their offset from the entry's stack pointer. A store
//! through an address that is not a known stack slot is taken to miss the
//! slots unless a stack address has escaped (stored to memory, or held in
//! another register at a call): then it clears them. A call inside the
//! function keeps the registers its own callee proves kept (to a depth),
//! returns with the stack pointer one return address above its call, and
//! may write its arguments' home space (the 32 bytes above the stack
//! pointer, x86-64 Windows) and everything below: those slots are
//! forgotten. A computed jump, a trap other than the unreachable marker,
//! a disagreement of the stack pointer where paths meet, or more than
//! [`STEPS`] blocks gives up: nothing is proven either way.
//!
//! A register is proven clobbered when some path writes it with a value
//! computed in the function (not loaded back from memory) and returns
//! without restoring it, or calls a function proven to clobber it. One
//! restored from a slot the walk lost track of is neither: callers keep
//! the calling convention's word for it.

use std::collections::{BTreeMap, HashMap};
use std::sync::Arc;

use relift_guest::Frontend;
use relift_ir::{BinOp, Block, ExtKind, Flow, Next, Op, Reg, Value};

/// The most blocks one proof evaluates.
const STEPS: usize = 4096;
/// How deep a proof follows calls inside the function.
pub(crate) const DEPTH: u32 = 3;
/// The bytes above the stack pointer a callee may write (x86-64 Windows'
/// home space; more than any other ABI's).
const HOME: i64 = 0x20;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Sym {
    /// The value register `.0` had at the entry, plus `.1`.
    Entry(Reg, i64),
    Const(u128),
    Unknown,
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct State {
    regs: HashMap<Reg, Sym>,
    /// Stack slots by offset from the entry's stack pointer: the value and
    /// its width in bytes.
    ///
    /// Shared between the states of the blocks that do not write a slot:
    /// a function's walk keeps one state per block, and most are copies.
    slots: Arc<BTreeMap<i64, (Sym, u32)>>,
    escaped: bool,
    /// Registers whose latest write on this path is a value the function
    /// computed, not its entry value and not a load.
    computed: Arc<std::collections::BTreeSet<Reg>>,
}

impl State {
    fn reg(&self, r: Reg) -> Sym {
        self.regs.get(&r).copied().unwrap_or(Sym::Unknown)
    }

    fn forget_overlapping(&mut self, off: i64, size: u32) {
        let end = off + i64::from(size);
        if self
            .slots
            .iter()
            .any(|(&o, &(_, s))| o + i64::from(s) > off && o < end)
        {
            Arc::make_mut(&mut self.slots)
                .retain(|&o, &mut (_, s)| o + i64::from(s) <= off || o >= end);
        }
    }

    /// Merges `other` into `self`; `None` when the stack pointers differ.
    fn join(&mut self, other: &State, sp: Reg) -> Option<bool> {
        if self.reg(sp) != other.reg(sp) {
            return None;
        }
        let mut changed = false;
        for (r, v) in &mut self.regs {
            if other.reg(*r) != *v && *v != Sym::Unknown {
                *v = Sym::Unknown;
                changed = true;
            }
        }
        if !Arc::ptr_eq(&self.slots, &other.slots)
            && self
                .slots
                .iter()
                .any(|(o, v)| other.slots.get(o) != Some(v))
        {
            Arc::make_mut(&mut self.slots).retain(|o, v| other.slots.get(o) == Some(v));
            changed = true;
        }
        if other.escaped && !self.escaped {
            self.escaped = true;
            changed = true;
        }
        if !Arc::ptr_eq(&self.computed, &other.computed)
            && other.computed.iter().any(|r| !self.computed.contains(r))
        {
            Arc::make_mut(&mut self.computed).extend(other.computed.iter().copied());
            changed = true;
        }
        Some(changed)
    }
}

/// What a proof needs: the function's instructions and the proofs of the
/// functions it calls.
pub(crate) trait Code {
    /// The lifted instruction at `pc`, if it lifts.
    fn block(&mut self, pc: u64) -> Option<Arc<Block>>;
    /// What the function at `target` proves about `regs`, to `depth`.
    fn keeps(&mut self, target: u64, regs: &[Reg], depth: u32) -> Proof;
}

/// What a function's code proves about registers.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct Proof {
    /// Given back unchanged on every path to a return.
    pub(crate) kept: Vec<Reg>,
    /// Changed on some path to a return.
    pub(crate) clobbered: Vec<Reg>,
}

fn sym(vals: &[Sym], v: Value) -> Sym {
    vals.get(v.index()).copied().unwrap_or(Sym::Unknown)
}

/// The registers of `regs` that the function at `entry` keeps, proven from
/// its code ([`self`]); `sp` is the stack pointer.
pub(crate) fn keeps(
    fe: &dyn Frontend,
    code: &mut dyn Code,
    entry: u64,
    regs: &[Reg],
    sp: Reg,
    depth: u32,
) -> Proof {
    let mut start = State {
        regs: HashMap::new(),
        slots: Arc::new(BTreeMap::new()),
        escaped: false,
        computed: Arc::new(std::collections::BTreeSet::new()),
    };
    start.regs.insert(sp, Sym::Entry(sp, 0));
    for &r in regs {
        start.regs.insert(r, Sym::Entry(r, 0));
    }
    let mut ins: HashMap<u64, State> = HashMap::new();
    ins.insert(entry, start);
    let mut work = vec![entry];
    let mut kept: Option<Vec<Reg>> = None;
    let mut clobbered: std::collections::BTreeSet<Reg> = std::collections::BTreeSet::new();
    // A return pops its return address when the frontend keeps it on the
    // stack; a call pushes it.
    let ra: i64 = if fe.return_on_stack() { 8 } else { 0 };
    let mut steps = 0usize;
    while let Some(pc) = work.pop() {
        steps += 1;
        if steps > STEPS {
            return Proof::default();
        }
        let Some(b) = code.block(pc) else {
            return Proof::default();
        };
        let mut st = ins[&pc].clone();
        let mut vals: Vec<Sym> = Vec::with_capacity(b.insts.len());
        // Whether each value comes from a load, through extensions and
        // extracts.
        let mut loaded: Vec<bool> = Vec::with_capacity(b.insts.len());
        for inst in &b.insts {
            loaded.push(match &inst.op {
                Op::Load { .. } => true,
                Op::Ext(_, x) | Op::Extract(x, _) => {
                    loaded.get(x.index()).copied().unwrap_or(false)
                }
                _ => false,
            });
            let full = inst.width.is_some_and(|w| w.bits() == 64);
            let v = match &inst.op {
                Op::Const(c) => Sym::Const(c.get()),
                Op::Get(r) => st.reg(*r),
                Op::Bin(op @ (BinOp::Add | BinOp::Sub), x, y) => {
                    match (sym(&vals, *x), sym(&vals, *y), op) {
                        (Sym::Entry(r, o), Sym::Const(c), BinOp::Add) if full => {
                            Sym::Entry(r, o.wrapping_add(c as i64))
                        }
                        (Sym::Const(c), Sym::Entry(r, o), BinOp::Add) if full => {
                            Sym::Entry(r, o.wrapping_add(c as i64))
                        }
                        (Sym::Entry(r, o), Sym::Const(c), BinOp::Sub) if full => {
                            Sym::Entry(r, o.wrapping_sub(c as i64))
                        }
                        _ => Sym::Unknown,
                    }
                }
                Op::Ext(ExtKind::Zero | ExtKind::Sign, x) if full => {
                    match (sym(&vals, *x), b.width_of(*x).map(|w| w.bits())) {
                        (s, Some(64)) => s,
                        _ => Sym::Unknown,
                    }
                }
                Op::Extract(x, 0) if full => sym(&vals, *x),
                Op::Load { addr, .. } => match sym(&vals, *addr) {
                    Sym::Entry(r, off) if r == sp => {
                        let size = inst.width.map_or(0, |w| w.bits() / 8);
                        match st.slots.get(&off) {
                            Some(&(v, s)) if s == size => v,
                            _ => Sym::Unknown,
                        }
                    }
                    _ => Sym::Unknown,
                },
                Op::Store { addr, value, .. } => {
                    let v = sym(&vals, *value);
                    if matches!(v, Sym::Entry(r, _) if r == sp) {
                        st.escaped = true;
                    }
                    let size = b.width_of(*value).map_or(0, |w| w.bits() / 8);
                    match sym(&vals, *addr) {
                        Sym::Entry(r, off) if r == sp => {
                            st.forget_overlapping(off, size);
                            Arc::make_mut(&mut st.slots).insert(off, (v, size));
                        }
                        _ if st.escaped && !st.slots.is_empty() => {
                            Arc::make_mut(&mut st.slots).clear();
                        }
                        _ => {}
                    }
                    Sym::Unknown
                }
                Op::Set(r, x) => {
                    let v = sym(&vals, *x);
                    st.regs.insert(*r, v);
                    if v == Sym::Entry(*r, 0) || loaded.get(x.index()).copied().unwrap_or(false) {
                        if st.computed.contains(r) {
                            Arc::make_mut(&mut st.computed).remove(r);
                        }
                    } else {
                        if !st.computed.contains(r) {
                            Arc::make_mut(&mut st.computed).insert(*r);
                        }
                    }
                    Sym::Unknown
                }
                _ => Sym::Unknown,
            };
            vals.push(v);
        }
        let mut succ: Vec<(u64, State)> = Vec::new();
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, _) => {
                if st.reg(sp) != Sym::Entry(sp, ra) {
                    return Proof::default();
                }
                let here: Vec<Reg> = regs
                    .iter()
                    .copied()
                    .filter(|&r| st.reg(r) == Sym::Entry(r, 0))
                    .collect();
                kept = Some(match kept {
                    None => here,
                    Some(k) => k.into_iter().filter(|r| here.contains(r)).collect(),
                });
                clobbered.extend(
                    regs.iter()
                        .copied()
                        .filter(|&r| st.reg(r) != Sym::Entry(r, 0) && st.computed.contains(&r)),
                );
                for t in b.select_targets() {
                    succ.push((t, st.clone()));
                }
            }
            (Flow::Call { ret }, next) => {
                let Sym::Entry(_, at) = st.reg(sp) else {
                    return Proof::default();
                };
                let held: Vec<Reg> = regs.to_vec();
                let inner = match next {
                    Next::Const(t) if depth > 0 => code.keeps(t, &held, depth - 1),
                    _ => Proof::default(),
                };
                for &r in &inner.clobbered {
                    if !st.computed.contains(&r) {
                        Arc::make_mut(&mut st.computed).insert(r);
                    }
                }
                if st
                    .regs
                    .iter()
                    .any(|(&r, &v)| r != sp && matches!(v, Sym::Entry(s, _) if s == sp))
                {
                    st.escaped = true;
                }
                let back = at + ra;
                for (&r, v) in &mut st.regs {
                    if r != sp && !inner.kept.contains(&r) {
                        *v = Sym::Unknown;
                    }
                }
                st.regs.insert(sp, Sym::Entry(sp, back));
                if st.escaped {
                    if !st.slots.is_empty() {
                        Arc::make_mut(&mut st.slots).clear();
                    }
                } else if st.slots.keys().any(|&o| o < back + HOME) {
                    Arc::make_mut(&mut st.slots).retain(|&o, _| o >= back + HOME);
                }
                succ.push((ret, st));
            }
            (Flow::Trap(c), _) if fe.unreachable_trap(c) => {}
            (Flow::Trap(_), _) => return Proof::default(),
            (_, Next::Const(t)) => succ.push((t, st)),
            (
                _,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                succ.push((taken, st.clone()));
                succ.push((not_taken, st));
            }
            (_, Next::Dynamic(_)) => return Proof::default(),
        }
        for (t, s) in succ {
            match ins.get_mut(&t) {
                None => {
                    ins.insert(t, s);
                    work.push(t);
                }
                Some(old) => match old.join(&s, sp) {
                    None => return Proof::default(),
                    Some(true) => work.push(t),
                    Some(false) => {}
                },
            }
        }
    }
    let kept = kept.unwrap_or_default();
    Proof {
        clobbered: clobbered
            .into_iter()
            .filter(|r| !kept.contains(r))
            .collect(),
        kept,
    }
}
