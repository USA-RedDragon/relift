//! Which register locals each point of a piece stores to the context and
//! reloads from it.
//!
//! A piece keeps guest registers in C locals. The context is brought up to
//! date only where something outside the piece can see it: before a call,
//! a trap, a guard's slow path, a sync point, a return and a jump out of
//! the piece. There the piece stores the registers that may be dirty, those
//! written since the locals and the context last agreed on every path to
//! that point (a forward dataflow). After a call, a trap, a slow path or a
//! sync point the context may have changed, and the piece reloads only the
//! registers that are live there: read, or stored as dirty, before every
//! path writes them (a backward dataflow over the stores just found). A
//! register outside both sets is not touched: its context field already
//! holds its value, and its local is never read before it is written.

use std::collections::HashMap;

use relift_ir::{Block, Flow, Next, Op, Reg};

use crate::func::Env;

/// A set of registers, by index, as bits.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub(crate) struct Regs(Vec<u64>);

impl Regs {
    pub(crate) fn new(regs: usize) -> Regs {
        Regs(vec![0; regs.div_ceil(64).max(1)])
    }

    pub(crate) fn insert(&mut self, r: Reg) {
        let i = r.index();
        self.0[i / 64] |= 1 << (i % 64);
    }

    pub(crate) fn contains(&self, r: Reg) -> bool {
        let i = r.index();
        self.0.get(i / 64).is_some_and(|w| w & (1 << (i % 64)) != 0)
    }

    /// Adds `o`; whether that changed the set.
    pub(crate) fn union(&mut self, o: &Regs) -> bool {
        let mut changed = false;
        for (a, b) in self.0.iter_mut().zip(&o.0) {
            let n = *a | b;
            changed |= n != *a;
            *a = n;
        }
        changed
    }

    fn with(&self, o: &Regs) -> Regs {
        let mut s = self.clone();
        s.union(o);
        s
    }

    fn and(&self, o: &Regs) -> Regs {
        Regs(self.0.iter().zip(&o.0).map(|(a, b)| a & b).collect())
    }

    fn is_empty(&self) -> bool {
        self.0.iter().all(|w| *w == 0)
    }

    pub(crate) fn without(&self, o: &Regs) -> Regs {
        Regs(self.0.iter().zip(&o.0).map(|(a, b)| a & !b).collect())
    }
}

/// What one instruction of a piece reads and writes, and where it goes.
struct Shape {
    /// Registers its operations read, before any of its writes.
    gets: Regs,
    /// Registers it writes, at its end.
    sets: Regs,
    /// Whether it has a guard, whose slow path stores and reloads.
    guard: bool,
    /// Whether it ends in a sync point.
    sync: bool,
    /// Whether that sync point's slow path is the shared one
    /// ([`shares_sync`]).
    shared_sync: bool,
    /// Whether it has no block and only stores and leaves.
    failed: bool,
}

/// The stores and reloads of one piece.
pub(crate) struct Plan {
    at: HashMap<u64, usize>,
    shapes: Vec<Shape>,
    dirty_in: Vec<Regs>,
    live_in: Vec<Regs>,
    exit_live: Vec<Regs>,
    /// The registers each call keeps in its locals ([`crate::callee`]),
    /// with the return address: a direct call of a lifted function that
    /// returns them unchanged.
    kept: Vec<Option<(u64, Regs)>>,
    lp_reg: Option<Reg>,
    empty: Regs,
    /// Whether the guards share slow paths, and the classes they share
    /// them by: what each class stores and reloads. A class holds the
    /// guards whose instructions start with the same registers dirty, so
    /// its slow path stores exactly what each of its guards needs stored
    /// and no guard makes a register live that it does not hold dirty.
    shared: Option<Vec<(Regs, Regs)>>,
    /// The class of each instruction with a guard, when they share.
    class: Vec<usize>,
    /// Whether the sync points [`shares_sync`] picks share slow paths, and
    /// what each stores and reloads.
    shared_sync: Option<(Regs, Regs)>,
    /// Registers stored at their only write outside the piece's cycles.
    flush: Regs,
}

/// Whether the sync point that ends `b` can go to a slow path shared with
/// other sync points: its exit is a plain jump to a constant address, so
/// after the sync the instruction only goes on there.
pub(crate) fn shares_sync(b: &Block) -> bool {
    matches!(b.insts.last().map(|i| &i.op), Some(Op::Sync))
        && matches!((b.exit.flow, b.exit.next), (Flow::Jump, Next::Const(_)))
}

impl Plan {
    fn local(&self, t: u64) -> Option<usize> {
        self.at.get(&t).copied()
    }

    /// The registers that may be dirty where the instruction at `pc`
    /// starts: what a guard or a failed instruction stores.
    pub(crate) fn dirty_in(&self, pc: u64) -> &Regs {
        self.at.get(&pc).map_or(&self.empty, |&k| &self.dirty_in[k])
    }

    /// The registers that may be dirty where the instruction at `pc` ends,
    /// after its writes: what its exit stores.
    pub(crate) fn dirty_out(&self, pc: u64) -> Regs {
        self.at
            .get(&pc)
            .map_or_else(|| self.empty.clone(), |&k| self.dirty_after(k))
    }

    fn dirty_after(&self, k: usize) -> Regs {
        self.dirty_in[k].with(&self.shapes[k].sets.without(&self.flush))
    }

    /// The writes of this instruction whose new values go straight to the context.
    pub(crate) fn flushed_at(&self, pc: u64) -> Regs {
        self.at.get(&pc).map_or(self.empty.clone(), |&k| {
            self.shapes[k].sets.and(&self.flush)
        })
    }

    /// The registers to load where the piece continues at `t` with the
    /// context up to date: none when `t` is outside the piece.
    pub(crate) fn live_at(&self, t: u64) -> &Regs {
        self.local(t).map_or(&self.empty, |k| &self.live_in[k])
    }

    /// The registers to reload after the sync point that ends `pc`.
    pub(crate) fn exit_live(&self, pc: u64) -> &Regs {
        self.at
            .get(&pc)
            .map_or(&self.empty, |&k| &self.exit_live[k])
    }

    /// The registers the call that ends `pc` keeps in its locals: they are
    /// live across it and not reloaded after it.
    pub(crate) fn kept(&self, pc: u64) -> &Regs {
        self.at
            .get(&pc)
            .and_then(|&k| self.kept[k].as_ref())
            .map_or(&self.empty, |k| &k.1)
    }

    pub(crate) fn none(&self) -> &Regs {
        &self.empty
    }

    /// The stores and reloads of each class of slow paths the piece's
    /// guards share, when they share them.
    pub(crate) fn shared(&self) -> Option<&[(Regs, Regs)]> {
        self.shared.as_deref()
    }

    /// The class of the slow path the guards of the instruction at `pc`
    /// share ([`Plan::shared`]).
    pub(crate) fn class(&self, pc: u64) -> usize {
        self.at.get(&pc).map_or(0, |&k| self.class[k])
    }

    /// The stores and reloads of the slow paths the piece's sync points
    /// share, when they share them.
    pub(crate) fn shared_sync(&self) -> Option<&(Regs, Regs)> {
        self.shared_sync.as_ref()
    }

    /// Whether the sync point that ends `pc` goes to the shared slow path.
    pub(crate) fn sync_shared_at(&self, pc: u64) -> bool {
        self.at
            .get(&pc)
            .is_some_and(|&k| self.shapes[k].shared_sync)
    }
}

/// The plan of the piece over `pcs` (all of them in the piece, in address
/// order); `clock` says whether its sync points are emitted.
pub(crate) fn plan(env: &Env<'_>, pcs: &[u64], clock: bool, lp_reg: Option<Reg>) -> Plan {
    let fe = env.fe;
    let n_regs = fe.regs().len();
    let empty = Regs::new(n_regs);
    let at: HashMap<u64, usize> = pcs.iter().enumerate().map(|(k, &pc)| (pc, k)).collect();
    let fp_state = fe.fp_state();
    let shapes: Vec<Shape> = pcs
        .iter()
        .map(|pc| {
            let mut s = Shape {
                gets: empty.clone(),
                sets: empty.clone(),
                guard: false,
                sync: false,
                shared_sync: false,
                failed: false,
            };
            let Some(b) = env.blocks.get(pc) else {
                s.failed = true;
                return s;
            };
            for i in &b.insts {
                match i.op {
                    Op::Get(r) => s.gets.insert(r),
                    Op::Set(r, _) => s.sets.insert(r),
                    Op::Fp(..) => fp_state.iter().for_each(|&r| s.gets.insert(r)),
                    Op::Guard(_, code) => {
                        s.guard = true;
                        if let Some(r) = fe.guard_state(code) {
                            s.gets.insert(r);
                        }
                    }
                    _ => {}
                }
            }
            s.sync = clock && matches!(b.insts.last().map(|i| &i.op), Some(Op::Sync));
            s.shared_sync = s.sync && shares_sync(b);
            s
        })
        .collect();
    let mut p = Plan {
        at,
        shapes,
        dirty_in: vec![empty.clone(); pcs.len()],
        live_in: vec![empty.clone(); pcs.len()],
        exit_live: vec![empty.clone(); pcs.len()],
        kept: pcs
            .iter()
            .map(|pc| kept(env, env.blocks.get(pc)?))
            .collect(),
        lp_reg,
        flush: empty.clone(),
        empty,
        shared: None,
        class: vec![0; pcs.len()],
        shared_sync: None,
    };
    let blocks: Vec<Option<&Block>> = pcs.iter().map(|pc| env.blocks.get(pc)).collect();
    // The in-piece successors an instruction reaches with its locals as
    // they are; a call, trap or slow path reloads before it goes on, so
    // its continuation starts clean.
    let jumps: Vec<Vec<usize>> = blocks
        .iter()
        .zip(pcs)
        .map(|(b, &pc)| match b {
            Some(b) => targets(env, b, pc)
                .into_iter()
                .filter_map(|t| p.local(t))
                .collect(),
            None => Vec::new(),
        })
        .collect();
    // The choice at an instruction goes to its alternatives before the
    // instruction runs, with the locals as they are where it starts.
    let pre: Vec<Vec<usize>> = pcs
        .iter()
        .map(|&pc| {
            crate::func::choices(env.alts, pc)
                .into_iter()
                .filter_map(|t| p.local(t))
                .collect()
        })
        .collect();
    if env.f.pads.is_empty() {
        p.flush = single_writes(env, &p, pcs, &blocks, &jumps, &pre);
    }
    let mut work: Vec<usize> = (0..pcs.len()).rev().collect();
    let mut queued = vec![true; pcs.len()];
    while let Some(k) = work.pop() {
        queued[k] = false;
        let out = p.dirty_after(k);
        let here = p.dirty_in[k].clone();
        for (j, from) in jumps[k]
            .iter()
            .map(|&j| (j, &out))
            .chain(pre[k].iter().map(|&j| (j, &here)))
        {
            if p.dirty_in[j].union(from) && !queued[j] {
                queued[j] = true;
                work.push(j);
            }
        }
    }
    // With more than one guard, the guards jump to slow paths they share,
    // one per set of registers dirty where their instructions start: each
    // stores that set, which its guards hold in their locals anyway. (One
    // path storing what any guard may find dirty would make every such
    // register live at every guard, and so loaded at every entry and
    // reloaded after every call.)
    let guards: usize = blocks
        .iter()
        .flatten()
        .map(|b| {
            b.insts
                .iter()
                .filter(|i| matches!(i.op, Op::Guard(_, code) if fe.terminal_guard_registers(code).is_none()))
                .count()
        })
        .sum();
    let shared_store = (guards > 1).then(|| {
        let mut classes: Vec<Regs> = Vec::new();
        let mut of: HashMap<&Regs, usize> = HashMap::new();
        for (k, s) in p.shapes.iter().enumerate() {
            if s.guard {
                let c = *of.entry(&p.dirty_in[k]).or_insert_with(|| {
                    classes.push(p.dirty_in[k].clone());
                    classes.len() - 1
                });
                p.class[k] = c;
            }
        }
        classes
    });
    // Likewise, with more than one sync point picked, they jump to one slow
    // path that stores what any of them may find dirty after its writes.
    // The stores take the locals as they are when the jump is made, so every
    // register stored must hold its value at each sync point that jumps.
    let syncs = p.shapes.iter().filter(|s| s.shared_sync).count();
    let sync_store = (syncs > 1).then(|| {
        let mut u = p.empty.clone();
        for (k, s) in p.shapes.iter().enumerate() {
            if s.shared_sync {
                u.union(&p.dirty_after(k));
            }
        }
        u
    });
    if sync_store.is_none() {
        for s in &mut p.shapes {
            s.shared_sync = false;
        }
    }
    let mut preds: Vec<Vec<usize>> = vec![Vec::new(); pcs.len()];
    for (k, js) in jumps.iter().enumerate() {
        for &j in js.iter().chain(&pre[k]) {
            preds[j].push(k);
        }
        if let Some(j) = p.kept[k].as_ref().and_then(|(ret, _)| p.local(*ret)) {
            preds[j].push(k);
        }
    }
    let mut work: Vec<usize> = (0..pcs.len()).collect();
    let mut queued = vec![true; pcs.len()];
    while let Some(k) = work.pop() {
        queued[k] = false;
        let s = &p.shapes[k];
        let (live, exit) = if s.failed {
            (p.dirty_in[k].clone(), p.empty.clone())
        } else {
            let out = p.dirty_after(k);
            let exit = exit_live(env, &p, k, pcs[k], blocks[k].expect("block"), &out);
            let end = if s.sync {
                exit.with(&out)
            } else {
                exit.clone()
            };
            let mut end = end;
            if s.shared_sync
                && let Some(u) = &sync_store
            {
                end.union(u);
            }
            let mut live = s.gets.with(&end.without(&s.sets));
            if s.guard || env.hooks_at(pcs[k]).is_some() {
                live.union(&p.dirty_in[k]);
            }
            for &a in &pre[k] {
                live.union(&p.live_in[a]);
            }
            (live, exit)
        };
        p.exit_live[k] = exit;
        if p.live_in[k] != live {
            p.live_in[k] = live;
            for &q in &preds[k] {
                if !queued[q] {
                    queued[q] = true;
                    work.push(q);
                }
            }
        }
    }
    p.shared_sync = sync_store.map(|u| {
        let mut r = p.empty.clone();
        for (k, s) in p.shapes.iter().enumerate() {
            if s.shared_sync {
                r.union(&p.exit_live[k]);
            }
        }
        (u, r)
    });
    p.shared = shared_store.map(|classes| {
        let mut out: Vec<(Regs, Regs)> =
            classes.into_iter().map(|u| (u, p.empty.clone())).collect();
        for (k, b) in blocks.iter().enumerate() {
            if let Some(b) = b
                && p.shapes[k].guard
            {
                let to = crate::func::guard_resume(env.links, env.alts, pcs[k], b);
                let r = p.live_at(to).clone();
                out[p.class[k]].1.union(&r);
            }
        }
        out
    });
    p
}

/// Track continuations even when they reload locals: a slow path can still
/// return to the same guest write, which must not become a per-iteration store.
fn single_writes(
    env: &Env<'_>,
    p: &Plan,
    pcs: &[u64],
    blocks: &[Option<&Block>],
    jumps: &[Vec<usize>],
    pre: &[Vec<usize>],
) -> Regs {
    let n = pcs.len();
    let mut succ = jumps.to_vec();
    let mut pred = vec![Vec::new(); n];
    for (k, edges) in succ.iter_mut().enumerate() {
        edges.extend(&pre[k]);
        if let Some(b) = blocks[k] {
            let continuation = match (b.exit.flow, b.exit.next) {
                (Flow::Call { ret }, _) => Some(ret),
                (Flow::Trap(_), Next::Const(t)) => Some(t),
                _ => None,
            };
            edges.extend(continuation.and_then(|t| p.local(t)));
            if p.shapes[k].guard {
                let t = crate::func::guard_resume(env.links, env.alts, pcs[k], b);
                edges.extend(p.local(t));
            }
        }
        for &j in edges.iter() {
            pred[j].push(k);
        }
    }
    // Iterative Kosaraju; guest functions can be much deeper than the host stack.
    let mut done = vec![false; n];
    let mut order = Vec::with_capacity(n);
    let mut stack = Vec::new();
    for k in 0..n {
        stack.push((k, false));
        while let Some((v, finish)) = stack.pop() {
            if finish {
                order.push(v);
            } else if !std::mem::replace(&mut done[v], true) {
                stack.push((v, true));
                stack.extend(succ[v].iter().map(|&j| (j, false)));
            }
        }
    }
    done.fill(false);
    let mut once = p.empty.clone();
    let mut excluded = p.empty.clone();
    let mut work = Vec::new();
    let mut component = Vec::new();
    for k in order.into_iter().rev() {
        if std::mem::replace(&mut done[k], true) {
            continue;
        }
        work.push(k);
        component.clear();
        while let Some(v) = work.pop() {
            component.push(v);
            work.extend(
                pred[v]
                    .iter()
                    .copied()
                    .filter(|&j| !std::mem::replace(&mut done[j], true)),
            );
        }
        if component.len() > 1 || succ[k].contains(&k) {
            for &v in &component {
                excluded.union(&p.shapes[v].sets);
            }
        } else {
            let sets = &p.shapes[k].sets;
            excluded.union(&once.and(sets));
            once.union(sets);
        }
    }
    for i in 0..env.fe.regs().len() {
        let r = Reg(i as u16);
        if !env.fe.live_after_return(env.f.entry, r) {
            excluded.insert(r);
        }
    }
    once.without(&excluded)
}

/// The constant targets the exit of `b` jumps to without a call between,
/// the fall-through of a conditional return or computed jump
/// ([`Block::fall_through`]) included.
fn targets(env: &Env<'_>, b: &Block, pc: u64) -> Vec<u64> {
    if env.links.external.contains(&pc) {
        return Vec::new();
    }
    let mut out = exit_targets(env, b);
    out.extend(env.links.returns.get(&pc).map(|&(ret, _)| ret));
    out.extend(env.links.guesses.get(&pc));
    out
}

fn exit_targets(env: &Env<'_>, b: &Block) -> Vec<u64> {
    match (b.exit.flow, b.exit.next) {
        (Flow::Jump, Next::Const(t)) => vec![t],
        (Flow::Call { .. }, Next::Const(t)) if env.transfers(b) => vec![t],
        (
            Flow::Jump,
            Next::Select {
                taken, not_taken, ..
            },
        ) => vec![taken, not_taken],
        (Flow::Jump, Next::Dynamic(_)) => env
            .f
            .tables
            .get(&b.pc)
            .into_iter()
            .flatten()
            .copied()
            .chain(b.fall_through().map(|f| f.addr))
            .collect(),
        (Flow::Return, Next::Dynamic(_)) => b.fall_through().map(|f| f.addr).into_iter().collect(),
        _ => Vec::new(),
    }
}

/// The registers live where `b` leaves, after its writes, with `out` the
/// registers that may be dirty there.
fn exit_live(env: &Env<'_>, p: &Plan, k: usize, pcs_key: u64, b: &Block, out: &Regs) -> Regs {
    let side = |t: u64| match p.local(t) {
        Some(k) => p.live_in[k].clone(),
        None => out.clone(),
    };
    match (b.exit.flow, b.exit.next) {
        (Flow::Return, _) => {
            let mut s = out.clone();
            for t in targets(env, b, pcs_key) {
                s.union(&side(t));
            }
            s
        }
        (Flow::Call { .. }, Next::Const(t)) if env.transfers(b) => side(t),
        (Flow::Call { .. } | Flow::Trap(_), _) => {
            let mut s = out.clone();
            if let Some(r) = p.lp_reg {
                s.insert(r);
            }
            if let Some((ret, kept)) = p.kept[k].as_ref() {
                s.union(&side_kept(p, *ret, kept));
            }
            if let Some(&edge) = env.links.guesses.get(&pcs_key) {
                s.union(&side(edge));
            }
            s
        }
        (Flow::Jump, Next::Const(_)) if env.links.external.contains(&pcs_key) => out.clone(),
        (Flow::Jump, Next::Const(t)) => side(t),
        (
            Flow::Jump,
            Next::Select {
                taken, not_taken, ..
            },
        ) => side(taken).with(&side(not_taken)),
        (Flow::Jump, Next::Dynamic(_)) => {
            let mut s = out.clone();
            for t in targets(env, b, pcs_key) {
                s.union(&side(t));
            }
            s
        }
    }
}

/// The registers of `k` live at `ret`: those a call that keeps `k` needs in
/// its locals before it.
fn side_kept(p: &Plan, ret: u64, k: &Regs) -> Regs {
    p.live_at(ret).and(k)
}

/// The registers the call that ends `b` keeps, with its return address:
/// the callee-saved registers its callee, a lifted function called by name,
/// returns unchanged; `None` when that is none.
fn kept(env: &Env<'_>, b: &Block) -> Option<(u64, Regs)> {
    let (Flow::Call { ret }, Next::Const(t)) = (b.exit.flow, b.exit.next) else {
        return None;
    };
    let target = env.targets.get(&t)?;
    if !target.lifted || target.keeps == 0 {
        return None;
    }
    let k = env.shape.regs(target.keeps);
    (!k.is_empty()).then_some((ret, k))
}
