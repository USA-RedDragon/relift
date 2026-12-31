//! One guest function as one C function, or as several when its C would
//! be too large for one.
//!
//! A split function keeps its own name as a stub that sets `c->pc` to the
//! guest entry and tail-calls the first piece. Each piece is a C function
//! with the lifted signature over a run of the function's instructions: it
//! loads the registers it uses from the context, switches on `c->pc` to the
//! instruction it is entered at, and leaves for another piece by storing the
//! registers it wrote, setting `c->pc` to the target and tail-calling that
//! piece. The context then holds the full state at every transfer, as at a
//! call boundary, so a piece is entered like a function.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_guest::{Frontend, Home, ReturnLink};
use relift_ir::{BinOp, Block, Flow, IoMap, Next, Op, Reg, Value};

use crate::callee::Shape;
use crate::state::{Plan, Regs, plan};
use crate::time;
use crate::value::{Emitted, Lowering, VQ, cty, emit_op, inlined, reg, reg_ty, val, vectors};
use crate::{Alternatives, Choice, Function, GuessRange, Insn, Options, Targets};

/// One C function of an emitted guest function.
pub(crate) struct Piece {
    /// The C name.
    pub(crate) name: String,
    /// The C definition.
    pub(crate) text: String,
    /// The lowest guest address of the instructions it holds; none for a stub.
    pub(crate) first_pc: Option<u64>,
    pub(crate) guards: Vec<(u64, u32)>,
}

struct SlowGuard {
    call: String,
    to: u64,
    pc: u64,
    code: u32,
    class: usize,
}

/// What one function emitted.
pub(crate) struct Emitted1 {
    /// The C functions, the guest function's own name first; more than one
    /// when the function was split.
    pub(crate) pieces: Vec<Piece>,
    pub(crate) callees: BTreeSet<u64>,
    pub(crate) undefined: usize,
    /// The C expression of the function's `rl_fn_flags`.
    pub(crate) flags: &'static str,
    /// Each instruction other than the entry, with the C function that
    /// enters there by `c->pc`, when every instruction is an entry.
    pub(crate) inner: Vec<(u64, String)>,
}

impl Emitted1 {
    /// The bytes of C of all pieces.
    pub(crate) fn len(&self) -> usize {
        self.pieces.iter().map(|p| p.text.len()).sum()
    }
}

fn label(pc: u64) -> String {
    format!("L_{pc:x}")
}

/// How the instructions of a split function are divided.
struct Split {
    /// The piece of each instruction.
    piece_of: BTreeMap<u64, usize>,
    /// The C name of each piece.
    names: Vec<String>,
}

/// The site of a transfer no guest instruction makes (the resume of a
/// landing pad): the runtime's `RL_SITE_NONE`, which a stop report prints as
/// an unknown site.
const SITE_NONE: u64 = u64::MAX;

/// The most guards that share one slow path. Each shared path picks its
/// handler and its way back with a switch over the guard's number, which
/// clang's jump threading takes apart guard by guard at a cost that grows
/// with the square of the guards behind one path. A file whose largest
/// function has 2009 guards took 87 s at -O2 with clang 18 for arm64 and 58
/// s with clang 23 for x86-64, nearly all of it in jump threading; with
/// paths of 64 guards it takes 4.7 s and 4.0 s, and its code is a quarter
/// smaller. Paths of 32 to 128 guards measured about the same, and 64 gave
/// the smallest code.
const SHARED_GUARDS: usize = 64;

/// Even small switches can overlap: a guard can skip across a sync group,
/// and both switches jump back into the instruction stream. LLVM's Wasm
/// irreducible-flow repair then builds large dispatch loops. Bound the total
/// number of return sites in a C function, not just the size of each switch.
pub(crate) const SHARED_SITES: usize = 3 * SHARED_GUARDS;

struct Ctx<'a> {
    opts: &'a Options,
    fe: &'a dyn Frontend,
    f: &'a Function<'a>,
    targets: &'a Targets<'a>,
    callees: BTreeSet<u64>,
    hoisted: BTreeSet<Reg>,
    /// The landing-pad check's sp local, when the function has resume points.
    lp_sp: Option<String>,
    /// The division into pieces and the piece being written, when split.
    split: Option<(&'a Split, usize)>,
    /// The guest's I/O map.
    io: &'a IoMap,
    /// The C lvalue of the clock, when the piece keeps a budget local.
    clock: Option<&'static str>,
    /// Whether the registers stay in their homes ([`Options::regs_in_context`]).
    in_context: bool,
    /// Whether guest stores set write marks ([`Options::write_marks`]).
    marks: bool,
    /// The piece's stores and reloads.
    plan: &'a Plan,
    /// The registers that may be dirty where the code being written runs.
    dirty: Regs,
    /// The registers the piece writes.
    written: &'a BTreeSet<Reg>,
    /// The registers the piece has locals for.
    used: &'a BTreeSet<Reg>,
    /// The slow calls of the guards that share slow paths, with the
    /// address each continues at, the guard's own address and the class of
    /// slow path it shares ([`Plan::class`]).
    slow: Vec<SlowGuard>,
    /// The sync points that share slow paths: each one's call and the
    /// statements that go on after it.
    sync_slow: Vec<(String, String)>,
    /// The guest address of the instruction being written: the site a
    /// transfer through dispatch names when it misses, or [`SITE_NONE`].
    site: u64,
    /// The return check, when the frontend has one.
    link: Option<ReturnLink>,
    /// Where guesses may go.
    ranges: &'a [GuessRange],
    links: &'a crate::region::Links,
    /// Trampoline mode: calls and returns leave by tail calls.
    trampoline: bool,
    /// Trampoline mode with host calls ([`relift_guest::ReturnLink::host_deep`]):
    /// a call to code outside the function is a host call with the return
    /// check, and a return gives its target to the host caller.
    host_calls: bool,
    /// Checks resume through the runtime, and every loop has one.
    resume: bool,
    /// The function's alternatives.
    alts: Option<&'a Expanded>,
    /// Selector and fallthrough status in a specialized copy.
    run: Option<(bool, bool)>,
    work_armed: bool,
}

/// The label of the slow path that the `n`th guard (from 0) of `class`
/// shares ([`Plan::class`]): each holds at most [`SHARED_GUARDS`] guards.
fn slow_label(class: usize, n: usize) -> String {
    format!("rl_slow{class}_{}", n / SHARED_GUARDS)
}

/// The C local holding whether hoisted guard register `r` is nonzero.
fn flag(r: Reg) -> String {
    format!("g{}", reg(r))
}

/// Whether the call or return that ends `b` leaves by a transfer in a
/// function emitted with `trampoline` and `host_calls`: every one in
/// trampoline mode without host calls, and with them only a call to an
/// instruction of the function, which stays a jump there.
pub(crate) fn transfers(
    trampoline: bool,
    host_calls: bool,
    f: &Function<'_>,
    targets: &Targets<'_>,
    b: &Block,
) -> bool {
    match (b.exit.flow, b.exit.next) {
        (Flow::Call { .. } | Flow::Return, _) if !trampoline => false,
        (Flow::Call { .. } | Flow::Return, _) if !host_calls => true,
        (Flow::Call { .. }, Next::Const(t)) => inside(f, targets, t),
        _ => false,
    }
}

/// Whether a transfer to `t` stays in `f`: analysis puts in a function's
/// extent only code it owns, which may include an address that is also the
/// entry of another function (an address-taken label inside it), and a jump
/// there must keep the function's state rather than leave it.
fn inside(f: &Function<'_>, _targets: &Targets<'_>, t: u64) -> bool {
    f.insts.contains_key(&t)
}

impl Ctx<'_> {
    fn inside(&self, t: u64) -> bool {
        inside(self.f, self.targets, t)
    }

    /// Whether the call or return that ends `b` leaves by a transfer, as in
    /// trampoline mode, rather than as a host call or a host return.
    fn transfers(&self, b: &Block) -> bool {
        transfers(self.trampoline, self.host_calls, self.f, self.targets, b)
    }

    /// The statements that store the registers of `set` the piece writes
    /// (and the budget) to the context.
    /// The stores of the dirty registers before a return: only those the
    /// caller can still read.
    fn store_return(&self, set: &Regs) -> String {
        let mut live = Regs::new(self.fe.regs().len());
        for &r in self.written {
            if set.contains(r) && self.fe.live_after_return(self.f.entry, r) {
                live.insert(r);
            }
        }
        self.store(&live)
    }

    fn store(&self, set: &Regs) -> String {
        let mut t = String::new();
        if let Some(clk) = self.clock {
            let _ = write!(t, "{clk}.budget = {}; ", time::BUDGET);
        }
        t.push_str(&self.store_only(set));
        t.trim_end().to_string()
    }

    fn store_only(&self, set: &Regs) -> String {
        let mut t = String::new();
        let mut words: BTreeMap<String, Vec<(u32, Reg)>> = BTreeMap::new();
        for &r in self
            .written
            .iter()
            .filter(|r| !self.in_context && set.contains(**r))
        {
            match self.fe.home(r) {
                Home::Field(lv) if self.fe.regs().width(r).bits() == 128 => {
                    let _ = write!(t, "{lv} = rl_e_v2u({}); ", reg(r));
                }
                Home::Field(lv) => {
                    let _ = write!(t, "{lv} = {}; ", reg(r));
                }
                Home::Flag { word, bit } => words.entry(word).or_default().push((bit, r)),
            }
        }
        for (word, bits) in words {
            let mask: u64 = bits.iter().map(|(b, _)| 1u64 << b).sum();
            let _ = write!(t, "{word} = ({word} & ~{mask:#x}u)");
            for (bit, r) in bits {
                let _ = write!(t, " | ((uint32_t){} << {bit})", reg(r));
            }
            t.push_str("; ");
        }
        t.trim_end().to_string()
    }

    /// The statements that reload the registers of `set` from the context.
    fn reload(&self, set: &Regs) -> String {
        if self.in_context {
            let mut flags = self.plan.none().clone();
            self.hoisted.iter().for_each(|&r| flags.insert(r));
            return reload(self.fe, self.clock, &self.hoisted, &BTreeSet::new(), &flags);
        }
        reload(self.fe, self.clock, &self.hoisted, self.used, set)
    }

    /// `s` as an indented line of its own, or nothing when it is empty.
    fn line(s: &str, indent: &str) -> String {
        if s.is_empty() {
            String::new()
        } else {
            format!("{indent}{s}\n")
        }
    }

    fn work_label(&self, pc: u64) -> String {
        let label = label(pc);
        if self.work_armed {
            format!("{label}_work")
        } else {
            label
        }
    }

    fn original_label(&self, pc: u64) -> String {
        let suffix = if self.work_armed { "_work" } else { "" };
        format!("O_{pc:x}{suffix}")
    }

    fn work_entry(&self, pc: u64) -> String {
        let label = label(pc);
        if let Some(clock) = self.fe.work_clock() {
            format!("if ({}) goto {label}_work; goto {label};", clock.active)
        } else {
            format!("goto {label};")
        }
    }

    fn jump_after_work_change(&mut self, pc: u64) -> String {
        if self.fe.work_clock().is_some()
            && self.inside(pc)
            && self.split.is_none_or(|(s, k)| s.piece_of[&pc] == k)
        {
            self.work_entry(pc)
        } else {
            self.jump(pc)
        }
    }

    /// A transfer to the constant `t` that leaves no frame behind.
    fn jump(&mut self, t: u64) -> String {
        if self.inside(t) {
            if let Some((s, k)) = self.split {
                let to = s.piece_of[&t];
                if to != k {
                    return format!(
                        "{}c->pc = {}; RL_MUSTTAIL return {}(c, mem);",
                        self.lead(),
                        guest_pc(self.fe, t),
                        s.names[to]
                    );
                }
            }
            return format!("goto {};", self.work_label(t));
        }
        self.jump_external(t)
    }

    fn jump_external(&mut self, t: u64) -> String {
        if let Some(target) = self.targets.get(&t) {
            self.callees.insert(t);
            let name = target.name.clone();
            if self.trampoline {
                return format!(
                    "{}c->pc = {}; RL_MUSTTAIL return {name}(c, mem);",
                    self.lead(),
                    guest_pc(self.fe, t)
                );
            }
            return self.tail(&name);
        }
        format!(
            "{}RL_JUMP({}, {});",
            self.lead(),
            guest_pc(self.fe, t),
            guest_pc(self.fe, self.site)
        )
    }

    /// A tail transfer to the C function `f` that leaves the function.
    fn tail(&self, f: &str) -> String {
        format!("{}RL_MUSTTAIL return {f}(c, mem);", self.lead())
    }

    /// The guess for the computed transfer at `pc` ([`Function::guesses`]):
    /// the target, the C function it names and the condition under which
    /// it may be taken. Only a target outside the function, in one of
    /// [`Options::guess_ranges`], called by name and not a resume point.
    fn guess(&mut self, pc: u64, key: u64) -> Option<(u64, String, String)> {
        let &t = self
            .f
            .guesses
            .get(if self.links.active { &key } else { &pc })?;
        let local = if self.links.active && key & crate::ALT_KEY != 0 && t < 1 << 40 {
            (key ^ pc) | t
        } else {
            t
        };
        if self.inside(local) {
            return None;
        }
        let range = self.ranges.iter().find(|g| (g.lo..g.hi).contains(&t))?;
        let target = self.targets.get(&t).filter(|t| !t.resume_point)?;
        if range.cond.contains("$function") {
            self.callees.insert(t);
        }
        let cond = range
            .cond
            .replace("$target", &format!("UINT64_C({t:#x})"))
            .replace("$function", &target.name);
        Some((t, target.name.clone(), cond))
    }

    /// Skip the ABI spill/reload on a local region edge, but reset any
    /// frontend clock temporaries that would have been reset at a call.
    fn region_jump(&mut self, t: u64) -> String {
        let jump = self.jump(t);
        if let Some((_, reset)) = self.clock.and_then(|_| self.fe.clock_locals()) {
            format!("{reset} {jump}")
        } else {
            jump
        }
    }

    fn guessed_jump(&mut self, key: u64, t: u64) -> String {
        if let Some(&edge) = self.links.guesses.get(&key) {
            self.region_jump(edge)
        } else if self.links.active && key & crate::ALT_KEY != 0 {
            self.jump_external(t)
        } else {
            self.jump(t)
        }
    }

    /// Whether `t` is the entry of a lifted function that leaves only by
    /// returning, so that no cycle of transfers passes through it.
    fn leaf(&self, t: u64) -> bool {
        self.targets.get(&t).is_some_and(|t| t.leaf)
    }

    /// The stores of the dirty registers before a jump on the same line.
    fn lead(&self) -> String {
        let s = self.store(&self.dirty);
        if s.is_empty() { s } else { s + " " }
    }
}

/// The block as the emitter writes it: constants folded, operations that
/// give an operand unchanged dropped, and without the values nothing
/// observable uses.
/// The test hook of `Options::test_fault`: the first add, in address order,
/// becomes a subtract.
fn miscompile_first_add(blocks: &mut BTreeMap<u64, Block>) {
    let hit = blocks.values_mut().find_map(|b| {
        b.insts.iter_mut().find_map(|i| match &mut i.op {
            Op::Bin(op @ BinOp::Add, ..) => Some(op),
            _ => None,
        })
    });
    if let Some(op) = hit {
        *op = BinOp::Sub;
    }
}

fn prepare(b: &Block) -> Block {
    relift_ir::dce(&relift_ir::simplify(b))
}

/// The registers live after each instruction of `f`, by address, as a bit
/// set over the register file (bit `r % 64` of word `r / 64`), by backward
/// dataflow over the function's instructions.
///
/// Every register counts as live wherever the C stores the context: at
/// calls, traps, returns, tail calls, indirect jumps, guards, sync points
/// and instructions that do not lift. So a register is dead after an
/// instruction only when every path redefines it before it is read or
/// stored, and dropping its write there changes nothing observable.
fn live_out(
    f: &Function<'_>,
    targets: &Targets<'_>,
    blocks: &BTreeMap<u64, Block>,
    regs: usize,
    alts: Option<&Expanded>,
    links: &crate::region::Links,
    opts: &Options,
) -> BTreeMap<u64, Vec<u64>> {
    let words = regs.div_ceil(64);
    let mut all = vec![u64::MAX; words];
    if !regs.is_multiple_of(64)
        && let Some(last) = all.last_mut()
    {
        *last = (1u64 << (regs % 64)) - 1;
    }
    let pcs: Vec<u64> = f.insts.keys().copied().collect();
    let n = pcs.len();
    let at = |t: u64| pcs.binary_search(&t).ok();
    let set = |v: &mut [u64], r: usize| v[r / 64] |= 1 << (r % 64);
    // Uses (reads, or all registers where the context is stored inside the
    // instruction), definitions and in-function successors; `None` for an
    // instruction whose exit may leave the function.
    let mut uses = vec![0u64; n * words];
    let mut defs = vec![0u64; n * words];
    let mut succs: Vec<Option<Vec<usize>>> = Vec::with_capacity(n);
    let mut synced = vec![false; n];
    for (k, pc) in pcs.iter().enumerate() {
        let u = &mut uses[k * words..(k + 1) * words];
        let Some(b) = blocks.get(pc) else {
            u.copy_from_slice(&all);
            succs.push(None);
            continue;
        };
        let d = &mut defs[k * words..(k + 1) * words];
        let mut stores = false;
        for i in &b.insts {
            match i.op {
                Op::Get(r) => set(u, r.index()),
                Op::Set(r, _) => set(d, r.index()),
                Op::Guard(..) => stores = true,
                Op::Sync => synced[k] = true,
                _ => {}
            }
        }
        if stores || opts.hooks_at(hook_key(*pc, alts)).is_some() {
            u.copy_from_slice(&all);
        }
        let local = |t: u64| if inside(f, targets, t) { at(t) } else { None };
        if links.external.contains(pc) {
            succs.push(None);
            continue;
        }
        succs.push(match (b.exit.flow, b.exit.next) {
            (Flow::Jump, Next::Const(t)) => local(t).map(|t| vec![t]),
            (
                Flow::Jump,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => local(taken).zip(local(not_taken)).map(|(a, b)| vec![a, b]),
            _ => None,
        });
    }
    let pre: Vec<Vec<usize>> = pcs
        .iter()
        .map(|&pc| choices(alts, pc).into_iter().filter_map(&at).collect())
        .collect();
    let mut preds: Vec<Vec<usize>> = vec![Vec::new(); n];
    for (k, s) in succs.iter().enumerate() {
        for &t in s.iter().flatten().chain(&pre[k]) {
            preds[t].push(k);
        }
    }
    let mut live_in = vec![0u64; n * words];
    let mut out = vec![0u64; n * words];
    let mut queued = vec![true; n];
    let mut work: Vec<usize> = (0..n).collect();
    while let Some(k) = work.pop() {
        queued[k] = false;
        let mut o = vec![0u64; words];
        match &succs[k] {
            _ if synced[k] => o.copy_from_slice(&all),
            None => o.copy_from_slice(&all),
            Some(ts) => {
                for &t in ts {
                    for (a, b) in o.iter_mut().zip(&live_in[t * words..(t + 1) * words]) {
                        *a |= *b;
                    }
                }
            }
        }
        let mut changed = false;
        for w in 0..words {
            let mut li = uses[k * words + w] | (o[w] & !defs[k * words + w]);
            for &a in &pre[k] {
                li |= live_in[a * words + w];
            }
            if live_in[k * words + w] != li {
                live_in[k * words + w] = li;
                changed = true;
            }
        }
        out[k * words..(k + 1) * words].copy_from_slice(&o);
        if changed {
            for &p in &preds[k] {
                if !queued[p] {
                    queued[p] = true;
                    work.push(p);
                }
            }
        }
    }
    pcs.iter()
        .enumerate()
        .map(|(k, &pc)| (pc, out[k * words..(k + 1) * words].to_vec()))
        .collect()
}

/// `blocks` without the register writes no later instruction can see
/// ([`live_out`]), and without the values only those writes used.
fn drop_dead_sets(
    fe: &dyn Frontend,
    f: &Function<'_>,
    targets: &Targets<'_>,
    blocks: BTreeMap<u64, Block>,
    alts: Option<&Expanded>,
    links: &crate::region::Links,
    opts: &Options,
) -> BTreeMap<u64, Block> {
    let regs = fe.regs();
    let live = live_out(f, targets, &blocks, regs.len(), alts, links, opts);
    blocks
        .into_iter()
        .map(|(pc, mut b)| {
            let mut dropped = false;
            if let Some(l) = live.get(&pc) {
                for i in &mut b.insts {
                    if let Op::Set(r, _) = i.op
                        && l[r.index() / 64] & (1 << (r.index() % 64)) == 0
                    {
                        // A read has no effect, so the pass below removes it.
                        i.op = Op::Get(r);
                        i.width = Some(regs.width(r));
                        dropped = true;
                    }
                }
            }
            if dropped {
                b = relift_ir::dce(&b);
            }
            (pc, b)
        })
        .collect()
}

/// The return addresses of the calls in `f` that are resume points.
fn resume_points(f: &Function<'_>, targets: &Targets<'_>) -> BTreeSet<u64> {
    f.pads
        .iter()
        .copied()
        .filter(|p| f.insts.contains_key(p))
        .chain(f.insts.values().filter_map(|i| match i {
            Insn::Lifted { block: b, .. } => match (b.exit.flow, b.exit.next) {
                (Flow::Call { ret }, Next::Const(t))
                    if targets.get(&t).is_some_and(|t| t.resume_point) =>
                {
                    Some(ret)
                }
                _ => None,
            },
            Insn::Failed(_) => None,
        }))
        .collect()
}

/// The keys of the alternatives the choice at instruction key `pc` may go
/// to before the instruction runs: none for an alternative or an address
/// without a choice.
pub(crate) fn choices(alts: Option<&Expanded>, pc: u64) -> Vec<u64> {
    let Some(a) = alts else {
        return Vec::new();
    };
    let mut out: Vec<u64> = a
        .dispatch
        .get(&pc)
        .into_iter()
        .flatten()
        .map(|&v| crate::ver_key(a.versions[v - 1].resolved[&pc], v as u64))
        .collect();
    out.extend(
        a.at.get(&pc)
            .map(|c| {
                c.keys()
                    .into_iter()
                    .filter(|&k| k != pc)
                    .collect::<Vec<_>>()
            })
            .unwrap_or_default(),
    );
    out
}

/// The key the instruction with key `key` goes on to at guest address
/// `pc` without a jump (after a guard's slow path): the copy of `pc` in
/// the same loop version, when it has one.
pub(crate) fn cont(alts: Option<&Expanded>, key: u64, pc: u64) -> u64 {
    let v = crate::key_version(key) as usize;
    match alts.and_then(|a| a.versions.get(v.checked_sub(1)?)?.resolved.get(&pc)) {
        Some(&r) => crate::ver_key(r, v as u64),
        None => pc,
    }
}

/// A function's [`Alternatives`] with its loop versions.
pub(crate) struct Expanded {
    a: Alternatives,
    /// The versions each loop's first instruction may go to, by its key.
    dispatch: BTreeMap<u64, Vec<usize>>,
    /// The loop versions; version `v` is `versions[v - 1]`.
    versions: Vec<Version>,
}

impl std::ops::Deref for Expanded {
    type Target = Alternatives;
    fn deref(&self) -> &Alternatives {
        &self.a
    }
}

/// One copy of a loop with its choices made.
struct Version {
    /// The C local, set at the function's start, that is nonzero when the
    /// loop runs this copy.
    var: String,
    /// The key of the instruction run at each guest address of the loop.
    resolved: BTreeMap<u64, u64>,
}

/// What [`expand`] gives: the versions, the copies of lifted instructions
/// (key, block, raw word) and of the ones that failed.
type Expansion<'a> = (Expanded, Vec<(u64, Block, u64)>, Vec<(u64, Insn<'a>)>);

/// The most loop versions of one function.
const MAX_VERSIONS: usize = 1023;

/// `a` with the loop versions of `f`, and the instructions of the copies:
/// each with its exits that stay in the loop pointed at the copy.
fn expand<'a>(f: &Function<'a>, a: &Alternatives) -> Expansion<'a> {
    let mut ranges: Vec<(u64, u64)> = Vec::new();
    for (&key, i) in &f.insts {
        let Insn::Lifted { block: b, .. } = i else {
            continue;
        };
        if crate::key_version(key) != 0 || b.exit.flow != Flow::Jump {
            continue;
        }
        let ts = match b.exit.next {
            Next::Const(t) => vec![t],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) => Vec::new(),
        };
        for t in ts {
            if t <= b.pc && f.insts.contains_key(&t) {
                ranges.push((t, b.pc));
            }
        }
    }
    ranges.sort_unstable();
    let mut merged: Vec<(u64, u64)> = Vec::new();
    for (lo, hi) in ranges {
        match merged.last_mut() {
            Some(m) if lo <= m.1 => m.1 = m.1.max(hi),
            _ => merged.push((lo, hi)),
        }
    }
    let mut e = Expanded {
        a: a.clone(),
        dispatch: BTreeMap::new(),
        versions: Vec::new(),
    };
    let mut copies = Vec::new();
    let mut failed = Vec::new();
    for (lo, hi) in merged {
        let sw: Vec<usize> = a.switches_in(lo..=hi).into_iter().collect();
        if sw.is_empty() || e.versions.len() + sw.len() + 1 > MAX_VERSIONS {
            continue;
        }
        let pcs: Vec<u64> = f
            .insts
            .range(lo..=hi)
            .map(|(&k, _)| k)
            .filter(|&k| k == crate::key_pc(k))
            .collect();
        let mut fixed: Vec<Option<usize>> = vec![None];
        fixed.extend(sw.iter().map(|&x| Some(x)));
        for one in fixed {
            let v = e.versions.len() + 1;
            let on = |x: usize| Some(x) == one;
            let resolved: BTreeMap<u64, u64> = pcs
                .iter()
                .map(|&pc| (pc, a.at.get(&pc).map_or(pc, |c| c.pick(&on))))
                .collect();
            let lits: Vec<String> = sw
                .iter()
                .filter(|&&x| Some(x) != one)
                .map(|&x| a.cond[x].clone())
                .collect();
            let none = if lits.is_empty() {
                String::new()
            } else {
                format!("!({})", lits.join(" | "))
            };
            let cond = match (one, none.is_empty()) {
                (None, _) => none,
                (Some(x), true) => a.cond[x].clone(),
                (Some(x), false) => format!("{} && {none}", a.cond[x]),
            };
            let var = format!("rl_v{v}");
            let _ = writeln!(e.a.prologue, "    const int {var} = {cond};");
            for (&pc, &r) in &resolved {
                let to = |t: u64| {
                    resolved
                        .get(&t)
                        .map_or(t, |&r2| crate::ver_key(r2, v as u64))
                };
                let k = crate::ver_key(r, v as u64);
                match f.insts[&r] {
                    Insn::Lifted { block, raw } => {
                        let mut b = block.clone();
                        b.exit.next = match b.exit.next {
                            Next::Const(t) => Next::Const(to(t)),
                            Next::Select {
                                cond,
                                taken,
                                not_taken,
                            } => Next::Select {
                                cond,
                                taken: to(taken),
                                not_taken: to(not_taken),
                            },
                            n @ Next::Dynamic(_) => n,
                        };
                        if let Flow::Call { ret } = b.exit.flow {
                            b.exit.flow = Flow::Call { ret: to(ret) };
                        }
                        let _ = pc;
                        copies.push((k, b, raw));
                    }
                    i @ Insn::Failed(_) => failed.push((k, i)),
                }
            }
            e.dispatch.entry(lo).or_default().push(v);
            e.versions.push(Version { var, resolved });
        }
    }
    (e, copies, failed)
}

/// The constant addresses the instruction at `pc` may continue at.
fn successors(f: &Function<'_>, pc: u64, b: Option<&Block>) -> Vec<u64> {
    let Some(b) = b else {
        return Vec::new();
    };
    let mut out = vec![b.pc + u64::from(b.len)];
    match b.exit.next {
        Next::Const(t) => out.push(t),
        Next::Select {
            taken, not_taken, ..
        } => out.extend([taken, not_taken]),
        Next::Dynamic(_) => out.extend(f.tables.get(&pc).into_iter().flatten().copied()),
    }
    if let Flow::Call { ret } = b.exit.flow {
        out.push(ret);
    }
    out
}

/// Emits `f`; `targets` are every direct-call target of the module. A
/// function whose C is longer than `piece_bytes` is split into pieces of
/// about that size. With `anywhere` (the mask of instruction addresses),
/// every instruction is an entry: the function is written as a stub and
/// pieces, and each piece switches to any of its instructions. An address
/// with bits outside the mask is a continuation of the instruction at its
/// masked address, kept in that instruction's piece and not an entry.
pub(crate) fn emit_function(
    fe: &dyn Frontend,
    f: &Function<'_>,
    targets: &Targets<'_>,
    opts: &Options,
) -> Emitted1 {
    emit_linked(fe, f, targets, opts, &crate::region::Links::default())
}

pub(crate) fn emit_linked(
    fe: &dyn Frontend,
    f: &Function<'_>,
    targets: &Targets<'_>,
    opts: &Options,
    links: &crate::region::Links,
) -> Emitted1 {
    let exp;
    let copies;
    let wide;
    let f = match opts.alternatives.get(&f.entry) {
        Some(a) if opts.enter_anywhere.is_none() && !opts.trampoline && fe.clock().is_none() => {
            let (e, c, failed) = expand(f, a);
            exp = Some(e);
            copies = c;
            let mut g = f.clone();
            for (k, b, raw) in &copies {
                g.insts.insert(
                    *k,
                    Insn::Lifted {
                        block: b,
                        raw: *raw,
                    },
                );
            }
            g.insts.extend(failed);
            wide = g;
            &wide
        }
        Some(a) => {
            exp = Some(Expanded {
                a: a.clone(),
                dispatch: BTreeMap::new(),
                versions: Vec::new(),
            });
            f
        }
        None => {
            exp = None;
            f
        }
    };
    let piece_bytes = opts.piece_bytes.max(1);
    let io = &opts.io_map;
    let mask = opts
        .enter_anywhere
        .filter(|_| f.insts.contains_key(&f.entry))
        .map(|mask| {
            if exp.is_some() {
                mask & ((1 << crate::PC_BITS) - 1)
            } else {
                mask
            }
        });
    let anywhere = mask.is_some();
    let continuation = mask.map_or(0, |m| !m);
    let resumes = if opts.trampoline {
        BTreeSet::new()
    } else {
        resume_points(f, targets)
    };
    let mut blocks: BTreeMap<u64, Block> = f
        .insts
        .iter()
        .filter_map(|(&pc, i)| match i {
            Insn::Lifted { block, .. } => Some((pc, prepare(block))),
            Insn::Failed(_) => None,
        })
        .collect();
    if opts.test_fault == Some(f.entry) {
        miscompile_first_add(&mut blocks);
    }
    if opts.cold_unit && !anywhere && exp.is_none() && fe.clock().is_none() {
        let early = if opts.trampoline {
            trampoline_entries(f, &blocks, opts.preempt_resume)
        } else {
            BTreeSet::new()
        };
        let mut preds: BTreeMap<u64, usize> = BTreeMap::new();
        for (&pc, b) in &blocks {
            let to: BTreeSet<u64> = successors(f, pc, Some(b)).into_iter().collect();
            for t in to {
                *preds.entry(t).or_default() += 1;
            }
        }
        let hot = |pc: u64| {
            pc == f.entry
                || f.entries.contains_key(&pc)
                || f.pads.contains(&pc)
                || resumes.contains(&pc)
                || early.contains(&pc)
        };
        let start = |pc: u64| {
            hot(pc) || preds.get(&pc).copied().unwrap_or(0) != 1 || opts.hooks_at(pc).is_some()
        };
        let order: Vec<u64> = f.insts.keys().copied().collect();
        crate::ranges::cut(fe, &order, &mut blocks, &start, &hot);
    }
    let alts = exp.as_ref();
    let blocks = drop_dead_sets(fe, f, targets, blocks, alts, links, opts);
    let all: Vec<u64> = f.insts.keys().copied().collect();
    let shape = Shape::of(fe);
    let extras = if opts.trampoline {
        trampoline_entries(f, &blocks, opts.preempt_resume)
    } else {
        BTreeSet::new()
    };
    let env = Env {
        fe,
        f,
        targets,
        blocks: &blocks,
        resumes: &resumes,
        io,
        anywhere,
        continuation,
        in_context: opts.regs_in_context
            || (anywhere
                && !opts.hooks.is_empty()
                && all
                    .iter()
                    .any(|&pc| opts.hooks_at(hook_key(pc, alts)).is_some())),
        shape: &shape,
        ranges: &opts.guess_ranges,
        links,
        trampoline: opts.trampoline,
        host_calls: opts.trampoline && fe.return_link().is_some_and(|l| l.host_deep.is_some()),
        resume: opts.trampoline && opts.preempt_resume,
        count: opts.count_insns,
        marks: opts.write_marks,
        extras: &extras,
        opts,
        alts,
        guard: opts
            .entry_guard
            .then(|| guard_range(f, &blocks, alts.is_some())),
    };
    let whole = emit_piece(&env, &all, None);
    let more: Vec<(u64, &String)> = f
        .entries
        .iter()
        .filter(|(pc, _)| **pc != f.entry && blocks.contains_key(pc))
        .map(|(pc, n)| (*pc, n))
        .collect();
    if !anywhere
        && (alts.is_some()
            || (more.is_empty()
                && (all.len() < 2
                    || (whole.text.len() <= piece_bytes
                        && whole.sizes.values().map(|s| s.sites).sum::<usize>() <= SHARED_SITES))))
    {
        return Emitted1 {
            pieces: vec![Piece {
                name: f.name.clone(),
                text: whole.text,
                first_pc: None,
                guards: whole.guards,
            }],
            callees: whole.callees,
            undefined: whole.undefined,
            flags: whole.flags,
            inner: extras.iter().map(|&pc| (pc, f.name.clone())).collect(),
        };
    }
    // Divide in address order at instruction boundaries. Charge a masked
    // continuation to the instruction it must stay with.
    let mut piece_of = BTreeMap::new();
    let (mut k, mut size, mut sites) = (0, 0, 0);
    let base = |pc: u64| mask.map_or(pc, |m| pc & m);
    for pc in all.iter().filter(|&&pc| base(pc) == pc) {
        let cost = &whole.sizes[pc];
        if size > 0 && (size + cost.bytes > piece_bytes || sites + cost.sites > SHARED_SITES) {
            k += 1;
            size = 0;
            sites = 0;
        }
        size += cost.bytes;
        sites += cost.sites;
        piece_of.insert(*pc, k);
    }
    for pc in all.iter().filter(|&&pc| base(pc) != pc) {
        let to = piece_of.get(&base(*pc)).copied().unwrap_or(k);
        piece_of.insert(*pc, to);
    }
    let split = Split {
        piece_of,
        names: (0..=k)
            .map(|i| format!("{}_part{}", f.name, i + 1))
            .collect(),
    };
    let mut pieces = vec![Piece {
        name: f.name.clone(),
        text: format!(
            "\nRL_TEXT RL_LIFTED({})\n{{\n    c->pc = {};\n{}    RL_MUSTTAIL return {}(c, mem);\n}}\n",
            f.name,
            guest_pc(fe, f.entry),
            entry_guard(env.guard, "c->pc"),
            split.names[split.piece_of[&f.entry]]
        ),
        first_pc: None,
        guards: Vec::new(),
    }];
    let mut callees = BTreeSet::new();
    let mut undefined = 0;
    let mut flags = whole.flags;
    for (i, name) in split.names.iter().enumerate() {
        let pcs: Vec<u64> = all
            .iter()
            .copied()
            .filter(|pc| split.piece_of[pc] == i)
            .collect();
        let p = emit_piece(&env, &pcs, Some((&split, i)));
        callees.extend(p.callees);
        undefined += p.undefined;
        flags = p.flags;
        pieces.push(Piece {
            name: name.clone(),
            text: p.text,
            first_pc: pcs.first().copied(),
            guards: p.guards,
        });
    }
    for (pc, name) in &more {
        pieces.push(Piece {
            name: (*name).clone(),
            text: format!(
                "\nRL_TEXT RL_LIFTED({name})\n{{\n    c->pc = {};\n{}    RL_MUSTTAIL return {}(c, mem);\n}}\n",
                guest_pc(fe,*pc),entry_guard(env.guard, "c->pc"),
                split.names[split.piece_of[pc]]
            ),
            first_pc: None,
            guards: Vec::new(),
        });
    }
    let mut inner: BTreeMap<u64, String> = extras
        .iter()
        .map(|pc| (*pc, split.names[split.piece_of[pc]].clone()))
        .collect();
    if anywhere {
        inner.extend(
            all.iter()
                .filter(|&&pc| pc != f.entry && base(pc) == pc)
                .map(|pc| (*pc, split.names[split.piece_of[pc]].clone())),
        );
    }
    let inner: Vec<(u64, String)> = inner.into_iter().collect();
    Emitted1 {
        pieces,
        callees,
        undefined,
        flags,
        inner,
    }
}

/// The guest bytes of `f`: from its lowest instruction to the end of its
/// highest.
fn guard_range(f: &Function<'_>, blocks: &BTreeMap<u64, Block>, packed: bool) -> (u64, u64) {
    let lo = f.insts.keys().next().copied().unwrap_or(f.entry);
    let hi = blocks
        .iter()
        .map(|(&key, b)| {
            let pc = if packed { crate::key_pc(key) } else { key };
            pc + u64::from(b.len.max(1))
        })
        .max()
        .unwrap_or(lo + 1);
    (lo, hi)
}

/// The entry guard statement of a function with guest bytes `range`,
/// entered at the C expression `pc`; empty without one.
fn entry_guard(range: Option<(u64, u64)>, pc: &str) -> String {
    range.map_or_else(String::new, |(lo, hi)| {
        format!("    RL_ENTRY_GUARD({pc}, UINT64_C({lo:#x}), UINT64_C({hi:#x}));\n")
    })
}

/// What every piece of a function is emitted from.
#[derive(Clone, Copy)]
pub(crate) struct Env<'a> {
    pub(crate) fe: &'a dyn Frontend,
    pub(crate) f: &'a Function<'a>,
    pub(crate) targets: &'a Targets<'a>,
    pub(crate) blocks: &'a BTreeMap<u64, Block>,
    pub(crate) resumes: &'a BTreeSet<u64>,
    io: &'a IoMap,
    pub(crate) anywhere: bool,
    /// The address bits of continuation blocks, which are never piece entries.
    continuation: u64,
    in_context: bool,
    pub(crate) shape: &'a Shape,
    ranges: &'a [GuessRange],
    pub(crate) links: &'a crate::region::Links,
    /// Trampoline mode.
    pub(crate) trampoline: bool,
    /// Trampoline mode with host calls ([`Ctx::host_calls`]).
    pub(crate) host_calls: bool,
    resume: bool,
    count: bool,
    marks: bool,
    /// The entries a trampoline-mode function has besides its first: the
    /// instructions the table enters at with the context up to date.
    pub(crate) extras: &'a BTreeSet<u64>,
    opts: &'a Options,
    /// The function's alternatives: it is one piece that takes the
    /// switches at its start.
    pub(crate) alts: Option<&'a Expanded>,
    /// The guest bytes of the function, for the entry guard, when it has one.
    guard: Option<(u64, u64)>,
}

impl Env<'_> {
    pub(crate) fn hooks_at(&self, pc: u64) -> Option<&[crate::Hook]> {
        self.opts.hooks_at(hook_key(pc, self.alts))
    }

    /// Whether the call or return that ends `b` leaves by a transfer.
    pub(crate) fn transfers(&self, b: &Block) -> bool {
        transfers(self.trampoline, self.host_calls, self.f, self.targets, b)
    }
}

/// The continuation of a returning guard slow path, including a region copy.
pub(crate) fn guard_resume(
    links: &crate::region::Links,
    alts: Option<&Expanded>,
    key: u64,
    b: &Block,
) -> u64 {
    links
        .guard_resume
        .get(&key)
        .copied()
        .unwrap_or_else(|| cont(alts, key, b.pc + u64::from(b.len)))
}

#[derive(Default)]
struct Cost {
    bytes: usize,
    sites: usize,
}

/// One emitted C function over the instructions `pcs` of `f`.
struct Written {
    text: String,
    guards: Vec<(u64, u32)>,
    callees: BTreeSet<u64>,
    undefined: usize,
    flags: &'static str,
    /// The C bytes and shared slow-path return sites per instruction.
    sizes: BTreeMap<u64, Cost>,
}

fn emit_piece(env: &Env<'_>, pcs: &[u64], split: Option<(&Split, usize)>) -> Written {
    let Env {
        fe,
        f,
        targets,
        blocks,
        resumes,
        io,
        anywhere,
        continuation,
        in_context,
        ranges,
        links,
        trampoline,
        host_calls,
        resume,
        count,
        marks,
        extras,
        alts,
        ..
    } = *env;
    let lp_reg = fe.stack_pointer().filter(|_| !resumes.is_empty());
    let mut used: BTreeSet<Reg> = BTreeSet::new();
    let mut written: BTreeSet<Reg> = BTreeSet::new();
    let mut has_fp = false;
    let entry_returns: BTreeMap<u64, Block> = pcs
        .iter()
        .filter_map(|&pc| {
            let hs = env.hooks_at(pc)?;
            if !hs.iter().any(|h| h.may_return) {
                return None;
            }
            let Insn::Lifted { block, .. } = &f.insts[&pc] else {
                return None;
            };
            fe.entry_return(block).map(|ret| (pc, prepare(&ret)))
        })
        .collect();
    let piece_blocks = || {
        pcs.iter()
            .filter_map(|pc| blocks.get(pc))
            .chain(entry_returns.values())
    };
    let clock = fe.clock().filter(|_| piece_blocks().any(time::uses_clock));
    let mut hoisted: BTreeSet<Reg> = BTreeSet::new();
    for b in piece_blocks() {
        for inst in &b.insts {
            match inst.op {
                Op::Get(r) => {
                    used.insert(r);
                }
                Op::Set(r, _) => {
                    used.insert(r);
                    written.insert(r);
                }
                Op::Fp(..) => has_fp = true,
                Op::Guard(_, code) => {
                    if let Some(r) = fe.guard_state(code) {
                        hoisted.insert(r);
                    }
                }
                _ => {}
            }
        }
    }
    if has_fp {
        used.extend(fe.fp_state());
    }
    used.extend(hoisted.iter().copied());
    used.extend(lp_reg);
    let regs = fe.regs();
    let name = split.map_or(f.name.as_str(), |(s, k)| s.names[k].as_str());
    // The instructions the piece is entered at with the context up to date.
    let entries: BTreeSet<u64> = match split {
        None => [f.entry].into(),
        Some((s, k)) => {
            let own: BTreeSet<u64> = pcs.iter().copied().collect();
            let mut entries: BTreeSet<u64> = BTreeSet::new();
            for (&pc, &p) in &s.piece_of {
                let from = if p == k {
                    Vec::new()
                } else {
                    successors(f, pc, blocks.get(&pc))
                };
                entries.extend(
                    from.into_iter()
                        .filter(|t| own.contains(t) && inside(f, targets, *t)),
                );
            }
            if own.contains(&f.entry) {
                entries.insert(f.entry);
            }
            if s.piece_of.len() > own.len() {
                entries.extend(resumes.iter().filter(|r| own.contains(r)));
            }
            if anywhere {
                entries.extend(own.iter().copied().filter(|pc| pc & continuation == 0));
            }
            entries.extend(f.entries.keys().filter(|pc| own.contains(pc)));
            entries
        }
    };
    let plan = plan(env, pcs, clock.is_some(), lp_reg);
    let mut load = Regs::new(regs.len());
    for &e in &entries {
        load.union(plan.live_at(e));
    }
    let mut t = String::new();
    let frame = fe.function_frame(f.entry, name, split.map(|(_, i)| i));
    if let Some((start, _)) = &frame {
        t.push_str(start);
    } else {
        let _ = writeln!(t, "\nRL_TEXT RL_LIFTED({name})\n{{");
    }
    // A piece that makes host calls starts again from the host entry when
    // the host stack is deep, so stack switches that never return cannot
    // grow it without bound.
    if let Some((deep, l)) = fe
        .return_link()
        .and_then(|l| Some((l.host_deep?, l)))
        .filter(|_| env.host_calls)
        && pcs
            .iter()
            .filter_map(|pc| blocks.get(pc))
            .any(|b| matches!(b.exit.flow, Flow::Call { .. }) && !env.transfers(b))
    {
        let _ = writeln!(
            t,
            "    if (RL_UNLIKELY({deep}))\n        return {}(c, c->pc, c->pc);",
            l.elsewhere
        );
    }
    if split.is_none() {
        let pc = if env.trampoline {
            "c->pc".to_string()
        } else {
            format!("UINT64_C({:#x})", f.entry)
        };
        t.push_str(&entry_guard(env.guard, &pc));
    }
    for &r in &used {
        let ty = if in_context {
            cty(regs.width(r))
        } else {
            reg_ty(regs.width(r))
        };
        let _ = match (fe.home(r), in_context) {
            (Home::Field(lv), true) => writeln!(t, "#define {} ({lv})", reg(r)),
            (Home::Flag { word, bit }, true) => {
                writeln!(t, "#define {} (({ty})(({word} >> {bit}) & 1u))", reg(r))
            }
            _ if !load.contains(r) => writeln!(t, "    {ty} {};", reg(r)),
            (Home::Field(lv), false) if ty == VQ => {
                writeln!(t, "    {ty} {} = rl_e_u2v({lv});", reg(r))
            }
            (Home::Field(lv), false) if regs.width(r).bits() == 64 => {
                writeln!(t, "    {ty} {} = rl_e_ld64(&{lv});", reg(r))
            }
            (Home::Field(lv), false) => writeln!(t, "    {ty} {} = {lv};", reg(r)),
            (Home::Flag { word, bit }, false) => {
                writeln!(t, "    {ty} {} = ({ty})(({word} >> {bit}) & 1u);", reg(r))
            }
        };
    }
    for &r in &hoisted {
        if in_context || load.contains(r) {
            let _ = writeln!(t, "    int {} = {};", flag(r), fe.guard_flag(r, &reg(r)));
        } else {
            let _ = writeln!(t, "    int {};", flag(r));
        }
    }
    if let Some(clk) = clock {
        let _ = writeln!(t, "    int64_t {} = {clk}.budget;", time::BUDGET);
        if let Some((decl, _)) = fe.clock_locals() {
            let _ = writeln!(t, "    {decl}");
        }
    }
    t.push_str("    uint64_t rc;\n    (void)rc;\n");
    if let Some(a) = alts {
        t.push_str(&a.prologue);
    }
    if plan.shared().is_some() {
        t.push_str("    unsigned rl_k = 0;\n");
    }
    if plan.shared_sync().is_some() {
        t.push_str("    unsigned rl_s = 0;\n");
    }
    let mut cx = Ctx {
        opts: env.opts,
        fe,
        f,
        targets,
        callees: BTreeSet::new(),
        hoisted,
        lp_sp: lp_reg.map(reg),
        split,
        io,
        clock,
        in_context,
        marks,
        dirty: Regs::new(regs.len()),
        plan: &plan,
        written: &written,
        used: &used,
        slow: Vec::new(),
        sync_slow: Vec::new(),
        site: 0,
        link: fe.return_link(),
        ranges,
        links,
        trampoline,
        host_calls,
        resume,
        alts,
        run: None,
        work_armed: false,
    };
    let runs = crate::runs::runs(env, pcs, &entries);
    let own: BTreeSet<u64> = pcs.iter().copied().collect();
    let more: Vec<u64> = extras
        .iter()
        .copied()
        .filter(|e| own.contains(e) && !entries.contains(e))
        .collect();
    if cx.clock.is_some() {
        t.push_str("    RL_E_BP_ENTRY();\n");
    }
    match split {
        None if more.is_empty() => {
            let _ = writeln!(t, "    {}", cx.work_entry(f.entry));
        }
        _ => {
            let first = entries.first().copied().or(pcs.first().copied());
            if let Some(base) = fe.code_base() {
                let _ = writeln!(t, "    switch (c->pc - {base}) {{");
            } else {
                t.push_str("    switch (c->pc) {\n");
            }
            for e in &entries {
                let _ = writeln!(t, "    case UINT64_C({e:#x}): {}", cx.work_entry(*e));
            }
            for e in &more {
                let _ = writeln!(
                    t,
                    "    case UINT64_C({e:#x}):\n{}        {}",
                    Ctx::line(&cx.reload(plan.live_at(*e)), "        "),
                    cx.work_entry(*e)
                );
            }
            if let Some(e) = first {
                let _ = writeln!(t, "    default: {}", cx.work_entry(e));
            }
            t.push_str("    }\n");
        }
    }
    let mut undefined = 0;
    let mut sizes = BTreeMap::new();
    for armed in [false, true]
        .into_iter()
        .take(if fe.work_clock().is_some() { 2 } else { 1 })
    {
        cx.work_armed = armed;
        for (k, &pc) in pcs.iter().enumerate() {
            let start = t.len();
            let sites = cx.slow.len() + cx.sync_slow.len();
            let _ = writeln!(t, "{}: {{", cx.work_label(pc));
            if count {
                t.push_str("    rl_count_insn();\n");
            }
            for &v in alts.and_then(|a| a.dispatch.get(&pc)).into_iter().flatten() {
                let ver = &alts.expect("versions").versions[v - 1];
                let _ = writeln!(
                    t,
                    "    if ({}) goto {};",
                    ver.var,
                    cx.work_label(crate::ver_key(ver.resolved[&pc], v as u64))
                );
            }
            if let Some((a, c)) = alts.and_then(|a| Some((a, a.at.get(&pc)?))) {
                let mut used_o = false;
                select(&cx, c, pc, &a.cond, &mut t, &mut used_o, true);
                if used_o {
                    let _ = writeln!(t, "{}:;", cx.original_label(pc));
                }
            }
            if let Some(run) = runs.get(&k) {
                for mode in [false, true] {
                    t.push_str(&run_copy(&mut cx, blocks, pcs, k, run, count, mode));
                }
            }
            let mut guarded = None;
            if let Some(hs) = env.hooks_at(pc) {
                let calls = hook_calls(&mut cx, hs, entry_returns.get(&pc), pc);
                if let Some(code) = fe.hook_guard() {
                    if let Some(b) = blocks.get(&pc) {
                        if pc == f.entry
                            || f.entries.contains_key(&pc)
                            || b.insts
                                .iter()
                                .any(|i| matches!(i.op, Op::Guard(_, c) if c == code))
                        {
                            guarded = Some((code, calls));
                        } else {
                            t.push_str(&calls);
                        }
                    }
                } else {
                    t.push_str(&calls);
                }
            }
            let body = match (&f.insts[&pc], blocks.get(&pc)) {
                (Insn::Lifted { raw, .. }, Some(b)) => block(&mut cx, b, *raw, pc, None, guarded),
                (Insn::Failed(e), _) => Err((e.insn, e.message.clone())),
                (Insn::Lifted { raw, .. }, None) => Err((*raw, "no block".into())),
            };
            match body {
                Ok(s) => match pcs.get(k + 1) {
                    Some(&n) => {
                        let goto = format!("    goto {};\n", cx.work_label(n));
                        t.push_str(s.strip_suffix(&goto).unwrap_or(&s));
                    }
                    None => t.push_str(&s),
                },
                Err((insn, _)) => {
                    undefined += usize::from(!armed);
                    let st = cx.store(plan.dirty_in(pc));
                    let _ = writeln!(
                        t,
                        "{}    return {};",
                        Ctx::line(&st, "    "),
                        fe.undefined(pc, insn)
                    );
                }
            }
            t.push_str("}\n");
            if split.is_none() {
                let cost = sizes
                    .entry(pc & !continuation)
                    .or_insert_with(Cost::default);
                cost.bytes += t.len() - start;
                cost.sites += cx.slow.len() + cx.sync_slow.len() - sites;
            }
        }
    }
    let mut guards = Vec::new();
    if let Some(classes) = plan.shared() {
        let slow = std::mem::take(&mut cx.slow);
        let indexed = env.opts.indexed_guard_handler(fe).is_some();
        if indexed {
            guards.extend(slow.iter().map(|s| (s.pc, s.code)));
        }
        cx.dirty = Regs::new(regs.len());
        for (class, (store, reload)) in classes.iter().enumerate() {
            let st = cx.store(store);
            let rl = cx.reload(reload);
            let mine: Vec<usize> = (0..slow.len())
                .filter(|&k| slow[k].class == class)
                .collect();
            for (g, ks) in mine.chunks(SHARED_GUARDS).enumerate() {
                let _ = writeln!(t, "{}:", slow_label(class, g * SHARED_GUARDS),);
                t.push_str(&Ctx::line(&st, "    "));
                if indexed {
                    let _ = writeln!(
                        t,
                        "    rc = rl_cold_guard(c, mem, rl_guard_base_{name} + rl_k);"
                    );
                } else {
                    t.push_str("    switch (rl_k) {\n");
                    for &k in ks {
                        let _ = writeln!(t, "    case {k}: rc = {}; break;", slow[k].call);
                    }
                    t.push_str("    default: __builtin_unreachable();\n    }\n");
                }
                let _ = writeln!(
                    t,
                    "    if (RL_UNLIKELY(rc))\n        return RL_PENDING;\n{}    switch (rl_k) {{",
                    Ctx::line(&rl, "    ")
                );
                for &k in ks {
                    cx.site = slow[k].pc;
                    let _ = writeln!(t, "    case {k}: {}", cx.jump_after_work_change(slow[k].to));
                }
                t.push_str("    default: __builtin_unreachable();\n    }\n");
            }
        }
    }
    if let Some((store, reload)) = plan.shared_sync() {
        let slow = std::mem::take(&mut cx.sync_slow);
        let st = cx.store(store);
        let rl = cx.reload(reload);
        let check = match &cx.lp_sp {
            Some(sp) => format!(
                "    if (RL_UNLIKELY(rc)) {{\n        if (c->pend.sp == {sp})\n            goto lp_dispatch;\n        return RL_PENDING;\n    }}"
            ),
            None => "    if (RL_UNLIKELY(rc))\n        return RL_PENDING;".to_string(),
        };
        let groups = slow.len().div_ceil(SHARED_GUARDS).max(1);
        for g in 0..groups {
            let ks = g * SHARED_GUARDS..((g + 1) * SHARED_GUARDS).min(slow.len());
            let _ = writeln!(
                t,
                "rl_sync{g}:\n{}    switch (rl_s) {{",
                Ctx::line(&st, "    ")
            );
            for k in ks.clone() {
                let _ = writeln!(t, "    case {k}: rc = {}; break;", slow[k].0);
            }
            let _ = writeln!(
                t,
                "    default: __builtin_unreachable();\n    }}\n{check}\n{}    switch (rl_s) {{",
                Ctx::line(&rl, "    ")
            );
            for k in ks {
                let _ = writeln!(t, "    case {k}: {{\n{}\n    }}", slow[k].1);
            }
            t.push_str("    default: __builtin_unreachable();\n    }\n");
        }
    }
    if lp_reg.is_some() {
        t.push_str("lp_dispatch:\n    switch (c->pend.pc) {\n");
        for r in resumes {
            cx.dirty = Regs::new(regs.len());
            cx.site = SITE_NONE;
            let next = cx.jump_after_work_change(*r);
            let rl = cx.reload(plan.live_at(*r));
            let _ = writeln!(
                t,
                "    case UINT64_C({r:#x}):\n        c->pend.kind = RL_PEND_NONE;\n{}        {next}",
                Ctx::line(&rl, "        ")
            );
        }
        let _ = writeln!(
            t,
            "    default:\n        break;\n    }}\n    rl_bad_resume(c, mem, UINT64_C({:#x}));",
            f.entry
        );
    }
    for &r in used.iter().filter(|_| in_context) {
        let _ = writeln!(t, "#undef {}", reg(r));
    }
    t.push_str(frame.as_ref().map_or("}\n", |(_, end)| end.as_str()));
    // The text grew by doubling: keep only what it holds, as every piece of a
    // group waits in memory until the sink takes it.
    t.shrink_to_fit();
    Written {
        guards,
        text: t,
        callees: cx.callees,
        undefined,
        flags: if lp_reg.is_some() {
            "RL_FN_MAY_UNWIND | RL_FN_LANDING_PADS"
        } else {
            "RL_FN_MAY_UNWIND"
        },
        sizes,
    }
}

/// Specialize a whole run or roll back the copy and its slow exits.
fn run_copy(
    cx: &mut Ctx<'_>,
    blocks: &BTreeMap<u64, Block>,
    pcs: &[u64],
    k: usize,
    run: &crate::runs::Run,
    count: bool,
    mode: bool,
) -> String {
    let dirty = cx.dirty.clone();
    let (slow, sync_slow) = (cx.slow.len(), cx.sync_slow.len());
    let mut copy = String::new();
    let mut whole = true;
    for j in k..=run.last {
        cx.run = Some((mode, j > k));
        let pc = pcs[j];
        let written = match (&cx.f.insts[&pc], blocks.get(&pc)) {
            (Insn::Lifted { raw, .. }, Some(b)) => block(cx, b, *raw, pc, None, None).ok(),
            _ => None,
        };
        let body = match written {
            Some(s) if j == run.last => Some(s),
            Some(s) => s
                .strip_suffix(&format!("    goto {};\n", cx.work_label(pcs[j + 1])))
                .map(str::to_string),
            None => None,
        };
        let Some(body) = body else {
            whole = false;
            break;
        };
        copy.push_str("    {\n");
        if count && j > k {
            copy.push_str("    rl_count_insn();\n");
        }
        copy.push_str(&body);
        copy.push_str("    }\n");
    }
    cx.run = None;
    cx.dirty = dirty;
    if !whole {
        cx.slow.truncate(slow);
        cx.sync_slow.truncate(sync_slow);
        return String::new();
    }
    format!(
        "    if (RL_LIKELY(({}) == {})) {{\n{copy}    }}\n",
        run.guard,
        u8::from(mode)
    )
}

/// The C that goes from the instruction at `pc` to the one `c` chooses:
/// a jump to an alternative, or on to the instruction under `pc` (by
/// falling through when `last`, else by a jump to `O_<pc>`, which sets
/// `used_o`).
fn select(
    cx: &Ctx<'_>,
    c: &Choice,
    pc: u64,
    cond: &[String],
    t: &mut String,
    used_o: &mut bool,
    last: bool,
) {
    match c {
        Choice::Key(k) if *k == pc => {
            if !last {
                let _ = writeln!(t, "    goto {};", cx.original_label(pc));
                *used_o = true;
            }
        }
        Choice::Key(k) => {
            let _ = writeln!(t, "    goto {};", cx.work_label(*k));
        }
        Choice::If { switch, on, off } => {
            let _ = writeln!(t, "    if (RL_UNLIKELY({})) {{", cond[*switch]);
            select(cx, on, pc, cond, t, used_o, false);
            t.push_str("    }\n");
            select(cx, off, pc, cond, t, used_o, last);
        }
    }
}

/// Whether the exit of `b` may jump back to its own or an earlier address
/// in the function: every loop has such an edge, and its fence makes the C
/// reload guest memory on each turn (docs/abi.md section 9).
fn loops_back(cx: &Ctx<'_>, b: &Block, key: u64) -> bool {
    if cx.links.original.contains_key(&key) {
        return false;
    }
    let back = |t: u64| crate::key_pc(t) <= b.pc && cx.inside(t);
    match (b.exit.flow, b.exit.next) {
        (Flow::Jump, Next::Const(t)) => back(t),
        (
            Flow::Jump,
            Next::Select {
                taken, not_taken, ..
            },
        ) => back(taken) || back(not_taken),
        _ => false,
    }
}

/// Whether the exit of `b` is a preemption point: a jump back inside the
/// function that closes a loop holding a call, a trap, a computed jump or
/// another loop, or a loop that waits on memory ([`waits`]); a computed
/// jump; or a jump or call to its own or a lower address outside the
/// function (recursion, a tail call back). Other loops (a copy, a hash, a
/// counted search) have no check of their own, so clang keeps unrolling
/// and vectorizing them: such a loop delays a preemption by one run of it,
/// until the loop or function around it reaches a check.
///
/// `view` gives the key of the instruction run at each address of the
/// loop ([`crate::Alternatives`]).
fn preempts(cx: &Ctx<'_>, b: &Block, view: &dyn Fn(u64) -> u64) -> bool {
    preempts_in(cx, b, 0, view)
}

fn preempts_in(cx: &Ctx<'_>, b: &Block, bias: u64, view: &dyn Fn(u64) -> u64) -> bool {
    let back = |t: u64| crate::key_pc(t) <= b.pc;
    if cx.resume {
        return resume_check(b);
    }
    let jump = |t: u64| {
        let t = crate::key_pc(t);
        if !back(t) {
            false
        } else if cx.inside(bias | t) {
            loop_has_work(cx, t, b.pc, bias, view) || waits(cx, t, b, bias, view)
        } else {
            !cx.leaf(t)
        }
    };
    match (b.exit.flow, b.exit.next) {
        (Flow::Return | Flow::Trap(_), _) => false,
        (Flow::Call { .. }, Next::Const(t)) => back(t) && !cx.leaf(t),
        (Flow::Call { .. }, _) => false,
        (Flow::Jump, Next::Const(t)) => jump(t),
        (
            Flow::Jump,
            Next::Select {
                taken, not_taken, ..
            },
        ) => jump(taken) || jump(not_taken),
        (Flow::Jump, Next::Dynamic(_)) => true,
    }
}

/// Where a preemption check goes: nowhere, on every path, or on the paths
/// where a C condition over the switches holds.
enum Need {
    No,
    Always,
    When(String),
}

impl Need {
    /// `None` for no check, else the condition (`None` for every path).
    fn cond(&self) -> Option<Option<&str>> {
        match self {
            Need::No => None,
            Need::Always => Some(None),
            Need::When(c) => Some(Some(c)),
        }
    }
}

/// The most switches whose combinations [`preempts_at`] walks one by one;
/// a loop over more has a check on every path.
const MAX_SWITCHES: usize = 12;

/// The most combinations one condition of [`preempts_at`] names; past it
/// the check is on every path.
const MAX_TERMS: usize = 64;

/// Whether the exit of `b`, the instruction with key `key`, is a
/// preemption point ([`preempts`]) under each combination of the switches
/// that choose the instructions of the loops it closes: the check is
/// emitted under exactly the combinations that need it. A loop over code
/// only alternatives reach, or over more than [`MAX_SWITCHES`] switches,
/// has it on every path that needs it anywhere.
fn preempts_at(cx: &Ctx<'_>, b: &Block, key: u64) -> Need {
    let plain = |v: bool| if v { Need::Always } else { Need::No };
    let Some(a) = cx.alts else {
        if let Some(ex) = cx.links.original.get(&key) {
            return plain(match (ex.flow, ex.next) {
                (Flow::Call { .. } | Flow::Jump, Next::Const(t)) => t <= b.pc && !cx.leaf(t),
                (Flow::Jump, Next::Dynamic(_)) => true,
                _ => false,
            });
        }
        let bias = if cx.links.active && key & crate::ALT_KEY != 0 {
            key ^ b.pc
        } else {
            0
        };
        return plain(preempts_in(cx, b, bias, &|pc| pc));
    };
    let v = crate::key_version(key) as usize;
    if v > 0 {
        let r = &a.versions[v - 1].resolved;
        return plain(preempts(cx, b, &|pc| r.get(&pc).copied().unwrap_or(pc)));
    }
    let backs: Vec<u64> = match b.exit.next {
        Next::Const(t) => vec![t],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => Vec::new(),
    };
    let lo = backs
        .into_iter()
        .filter(|&t| t <= b.pc && cx.inside(t))
        .min();
    let Some(lo) = lo.filter(|_| !cx.resume) else {
        return plain(preempts(cx, b, &|pc| pc));
    };
    let switches: Vec<usize> = a.switches_in(lo..=b.pc).into_iter().collect();
    if switches.is_empty() && key == b.pc && a.extra.range(lo..=b.pc).next().is_none() {
        return plain(preempts(cx, b, &|pc| pc));
    }
    let pick = |pc: u64, mask: u64| {
        a.at.get(&pc).map_or(pc, |c| {
            c.pick(&|s| {
                switches
                    .iter()
                    .position(|&x| x == s)
                    .is_some_and(|i| mask >> i & 1 != 0)
            })
        })
    };
    if switches.len() > MAX_SWITCHES || a.extra.range(lo..=b.pc).next().is_some() {
        return Need::Always;
    }
    let outcome: Vec<Option<bool>> = (0..1u64 << switches.len())
        .map(|mask| {
            (pick(b.pc, mask) == key)
                .then(|| preempts(cx, b, &|pc| if pc == b.pc { key } else { pick(pc, mask) }))
        })
        .collect();
    if !outcome.contains(&Some(true)) {
        return Need::No;
    }
    if !outcome.contains(&Some(false)) {
        return Need::Always;
    }
    let relevant: Vec<usize> = (0..switches.len())
        .filter(|&i| {
            (0..outcome.len()).any(|m| match (outcome[m], outcome[m ^ (1 << i)]) {
                (Some(x), Some(y)) => x != y,
                _ => false,
            })
        })
        .collect();
    let mut terms: BTreeSet<String> = BTreeSet::new();
    for (mask, o) in outcome.iter().enumerate() {
        if *o != Some(true) {
            continue;
        }
        let lits: Vec<String> = relevant
            .iter()
            .map(|&i| {
                let c = &a.cond[switches[i]];
                if mask >> i & 1 != 0 {
                    c.clone()
                } else {
                    format!("!{c}")
                }
            })
            .collect();
        terms.insert(lits.join(" && "));
    }
    if terms.len() > MAX_TERMS || terms.contains("") {
        return Need::Always;
    }
    if terms.len() == 1 {
        return Need::When(terms.into_iter().next().unwrap_or_default());
    }
    Need::When(
        terms
            .iter()
            .map(|t| format!("({t})"))
            .collect::<Vec<_>>()
            .join(" || "),
    )
}

/// Whether the exit of `b` has a check in resume mode: every jump back,
/// every computed jump and call, and every call to a lower address.
fn resume_check(b: &Block) -> bool {
    let back = |t: u64| crate::key_pc(t) <= b.pc;
    match (b.exit.flow, b.exit.next) {
        (Flow::Return | Flow::Trap(_), _) => false,
        (_, Next::Const(t)) => back(t),
        (
            _,
            Next::Select {
                taken, not_taken, ..
            },
        ) => back(taken) || back(not_taken),
        (_, Next::Dynamic(_)) => true,
    }
}

/// Whether the loop from `from` to its jump back `b` waits on memory: the
/// jump back or a branch out of the loop decides on a value that comes,
/// through the loop's instructions before it in address order, from a load
/// at an address the loop does not change (it reads one word again and
/// again), an exclusive store's status or an intrinsic (a clock read).
/// Such a loop may wait for a thread that needs its core (a spin-wait). A
/// loop that leaves on a value it loads from moving addresses (a compare,
/// a search) does not wait.
fn waits(cx: &Ctx<'_>, from: u64, b: &Block, bias: u64, view: &dyn Fn(u64) -> u64) -> bool {
    let regs = |blk: &Block, set: bool| -> BTreeSet<Reg> {
        blk.insts
            .iter()
            .filter_map(|i| match i.op {
                Op::Get(r) if !set => Some(r),
                Op::Set(r, _) if set => Some(r),
                _ => None,
            })
            .collect()
    };
    let mut written = BTreeSet::new();
    let at = |pc: u64| &cx.f.insts[&view(bias | pc)];
    for pc in
        cx.f.insts
            .range((bias | from)..=(bias | b.pc))
            .map(|(&pc, _)| pc & !bias)
    {
        match at(pc) {
            Insn::Lifted { block: p, .. } => {
                written.extend(regs(if pc == b.pc { b } else { p }, true))
            }
            Insn::Failed(_) => return true,
        }
    }
    let mut needed = BTreeSet::new();
    for pc in
        cx.f.insts
            .range((bias | from)..=(bias | b.pc))
            .map(|(&pc, _)| pc & !bias)
            .rev()
    {
        let Insn::Lifted { block: p, .. } = at(pc) else {
            return true;
        };
        let p = if pc == b.pc { b } else { p };
        let sets = regs(p, true);
        if !sets.is_disjoint(&needed) {
            let fixed = || regs(p, false).is_disjoint(&written);
            let source = p.insts.iter().any(|i| match i.op {
                Op::StoreExclusive { .. } | Op::Intrinsic(..) => true,
                Op::Load { .. } | Op::LoadExclusive { .. } => fixed(),
                _ => false,
            });
            if source {
                return true;
            }
            needed.retain(|r| !sets.contains(r));
            needed.extend(regs(p, false));
        }
        let leaves = |t: u64| crate::key_pc(t) < from || crate::key_pc(t) > b.pc;
        if let Next::Select {
            taken, not_taken, ..
        } = p.exit.next
            && (pc == b.pc || leaves(taken) || leaves(not_taken))
        {
            needed.extend(regs(p, false));
        }
    }
    false
}

/// Whether the instructions from `from` to the jump back at `to` hold a
/// call, a trap, a computed jump or another jump back.
fn loop_has_work(cx: &Ctx<'_>, from: u64, to: u64, bias: u64, view: &dyn Fn(u64) -> u64) -> bool {
    cx.f.insts
        .range((bias | from)..=(bias | to))
        .any(|(&key, _)| {
            let pc = key & !bias;
            let key = view(key);
            let Insn::Lifted { block: b, .. } = &cx.f.insts[&key] else {
                return true;
            };
            let back = |t: u64| crate::key_pc(t) <= pc && cx.inside(t);
            let exit = cx.links.original.get(&key).copied().unwrap_or(b.exit);
            match (exit.flow, exit.next) {
                (Flow::Call { .. } | Flow::Trap(_), _) | (_, Next::Dynamic(_)) => true,
                (Flow::Return, _) => false,
                _ if pc == to => false,
                (Flow::Jump, Next::Const(t)) => back(t),
                (
                    Flow::Jump,
                    Next::Select {
                        taken, not_taken, ..
                    },
                ) => back(taken) || back(not_taken),
            }
        })
}

/// The body of one instruction, or the raw word and reason it cannot be
/// emitted.
/// `key` is the instruction's key in the function ([`crate::alt_key`]).
fn block(
    cx: &mut Ctx<'_>,
    b: &Block,
    raw: u64,
    key: u64,
    extra_dirty: Option<&Regs>,
    mut guarded: Option<(u32, String)>,
) -> Result<String, (u64, String)> {
    cx.site = b.pc;
    let mut s = String::new();
    let mut sets = Vec::new();
    let vec = vectors(b, !cx.in_context);
    let mut inl = inlined(b, &vec);
    // The sync may run an interrupt handler, which changes the registers:
    // the exit takes the register as it was before the sync.
    if cx.clock.is_some() && matches!(b.insts.last().map(|i| &i.op), Some(Op::Sync)) {
        let target = match b.exit.next {
            Next::Select { cond, .. } => Some(cond),
            Next::Dynamic(v) => Some(v),
            Next::Const(_) => None,
        };
        if let Some(v) = target.filter(|v| matches!(b.insts[v.index()].op, Op::Get(_))) {
            inl[v.index()] = None;
        }
    }
    let mut zero: Vec<Reg> = Vec::new();
    let locals_stable_until_sets = cx.clock.is_none() && !cx.in_context;
    let uses = locals_stable_until_sets.then(|| crate::value::integer_uses(b));
    for (i, inst) in b.insts.iter().enumerate() {
        if inl[i].is_some() || uses.as_ref().is_some_and(|u| u[i] == 0) {
            continue;
        }
        if !cx.work_armed
            && let Op::Intrinsic(i) = &inst.op
            && cx.fe.work_clock().is_some_and(|c| c.retire == i.name)
        {
            continue;
        }
        if let Some((mode, continued)) = cx.run
            && matches!(&inst.op, Op::Intrinsic(c) if cx.fe.run_intrinsic(c.name))
            && let Some(stmt) = cx.fe.run_statement(b, mode, continued)
        {
            let _ = writeln!(s, "    {stmt}");
            continue;
        }
        let call = cx.clock.filter(|_| match &inst.op {
            Op::Intrinsic(i) => !cx.fe.clocked_intrinsic(i.name),
            _ => false,
        });
        if let Some(clk) = call {
            let _ = writeln!(s, "    {clk}.budget = {};", time::BUDGET);
        }
        let emitted = emit_op(
            cx.fe,
            b,
            i,
            &Lowering {
                inl: &inl,
                vec: &vec,
                vregs: !cx.in_context,
                marks: cx.marks,
            },
            &zero,
            cx.io,
        )
        .map_err(|m| (raw, m))?;
        match emitted {
            Emitted::Value(e) => {
                let ty = if vec[i] {
                    VQ
                } else {
                    cty(inst.width.unwrap_or(relift_ir::Width::W1))
                };
                if !vec[i] && e.len() <= 128 && uses.as_ref().is_some_and(|u| u[i] == 1) {
                    let cast_to_local_type = format!("(({ty})({e}))");
                    inl[i] = Some(cast_to_local_type);
                } else {
                    let _ = writeln!(s, "    {ty} v{i} = {e};");
                }
            }
            Emitted::Stmt(e) => {
                let _ = writeln!(s, "    {e};");
            }
            Emitted::Set(r, e) => sets.push((r, e)),
            Emitted::Guard(c, code) => {
                zero.extend(cx.fe.guard_state(code));
                let cond = match cx.fe.guard_state(code) {
                    Some(r) if cx.hoisted.contains(&r) => flag(r),
                    _ => inl[c.index()].clone().unwrap_or_else(|| val(c)),
                };
                if code == crate::ranges::RANGE_EXIT {
                    let st = cx.store(cx.plan.dirty_in(key));
                    let _ = writeln!(
                        s,
                        "    if (RL_UNLIKELY({cond})) {{\n{}        RL_JUMP(UINT64_C({:#x}), UINT64_C({:#x}));\n    }}",
                        Ctx::line(&st, "        "),
                        b.pc,
                        b.pc
                    );
                    continue;
                }
                if let Some(to) = cx.fe.guard_exit(code, b.pc, raw) {
                    let st = cx.store(cx.plan.dirty_in(key));
                    let _ = writeln!(
                        s,
                        "    if (RL_UNLIKELY({cond})) {{\n{}        RL_MUSTTAIL return {to}(c, mem);\n    }}",
                        Ctx::line(&st, "        ")
                    );
                    if let Some((_, calls)) = guarded.take_if(|(guard, _)| *guard == code) {
                        s.push_str(&calls);
                    }
                    continue;
                }
                let slow = cx
                    .fe
                    .guard_slow(code, b.pc, raw)
                    .unwrap_or_else(|| cx.fe.undefined(b.pc, raw));
                let slow = if cx.work_armed
                    && let Some(clock) = cx.fe.work_clock().filter(|c| c.skipped == code)
                {
                    format!("({}, {slow})", clock.skipped_retire)
                } else {
                    slow
                };
                if let Some(n) = cx.fe.terminal_guard_registers(code) {
                    let mut visible = Regs::new(n);
                    for &r in cx.written.iter().take_while(|r| r.index() < n) {
                        if cx.plan.dirty_in(key).contains(r) {
                            visible.insert(r);
                        }
                    }
                    let st = cx.store(&visible);
                    let _ = writeln!(
                        s,
                        "    if (RL_UNLIKELY({cond})) {{\n{}        return {slow};\n    }}",
                        Ctx::line(&st, "        ")
                    );
                    continue;
                }
                let to = guard_resume(cx.links, cx.alts, key, b);
                if cx.plan.shared().is_some() {
                    let k = cx.slow.len();
                    let class = cx.plan.class(key);
                    let n = cx.slow.iter().filter(|s| s.class == class).count();
                    cx.slow.push(SlowGuard {
                        call: slow,
                        to,
                        pc: b.pc,
                        code,
                        class,
                    });
                    let _ = writeln!(
                        s,
                        "    if (RL_UNLIKELY({cond})) {{ rl_k = {k}; goto {}; }}",
                        slow_label(class, n)
                    );
                    continue;
                }
                let st = cx.store(cx.plan.dirty_in(key));
                let rl = cx.reload(cx.plan.live_at(to));
                let saved = std::mem::replace(&mut cx.dirty, cx.plan.none().clone());
                let next = cx.jump(to);
                cx.dirty = saved;
                let _ = writeln!(
                    s,
                    "    if (RL_UNLIKELY({cond})) {{\n{}        rc = {slow};\n        if (RL_UNLIKELY(rc))\n            return RL_PENDING;\n{}        {next}\n    }}",
                    Ctx::line(&st, "        "),
                    Ctx::line(&rl, "        ")
                );
            }
        }
        if let Some(clk) = call {
            let _ = writeln!(s, "    {}", time::reload_budget(cx.fe, clk));
        }
    }
    let val = |v: Value| inl[v.index()].clone().unwrap_or_else(|| val(v));
    for (r, e) in sets {
        let _ = match cx.fe.home(r) {
            Home::Flag { word, bit } if cx.in_context => writeln!(
                s,
                "    {word} = ({word} & ~(1u << {bit})) | ((uint32_t)({e}) << {bit});"
            ),
            _ => writeln!(s, "    {} = {e};", reg(r)),
        };
        if cx.hoisted.contains(&r) {
            let _ = writeln!(s, "    {} = {};", flag(r), cx.fe.guard_flag(r, &reg(r)));
        }
    }
    if !cx.in_context
        && !cx.marks
        && cx.clock.is_some()
        && matches!(b.exit.next, Next::Const(_))
        && let [
            ..,
            relift_ir::Inst {
                op: Op::Tick(n), ..
            },
            relift_ir::Inst { op: Op::Sync, .. },
        ] = b.insts.as_slice()
        && let Some((guard, body)) = cx.fe.guarded_body(b, raw, reg)
    {
        s = format!(
            "    if (RL_LIKELY({guard})) {{\n        {body}\n        {} -= INT64_C({n});\n    }} else {{\n{s}    }}\n",
            time::BUDGET
        );
    }
    s.push_str(&Ctx::line(&cx.store_only(&cx.plan.flushed_at(key)), "    "));
    let check = match &cx.lp_sp {
        Some(sp) => format!(
            "    if (RL_UNLIKELY(rc)) {{\n        if (c->pend.sp == {sp})\n            goto lp_dispatch;\n        return RL_PENDING;\n    }}"
        ),
        None => "    if (RL_UNLIKELY(rc))\n        return RL_PENDING;".to_string(),
    };
    cx.dirty = cx.plan.dirty_out(key);
    if let Some(extra) = extra_dirty {
        cx.dirty.union(extra);
    }
    let stored = std::cell::OnceCell::new();
    let out_store = |cx: &Ctx<'_>| stored.get_or_init(|| cx.store(&cx.dirty));
    let (link, lp_sp) = (cx.link, cx.lp_sp.clone());
    let fe = cx.fe;
    let tail_site = cx.links.tail_calls.get(&key).copied();
    let site = tail_site.unwrap_or(b.pc);
    let returned = |ret: u64| match (link, &lp_sp) {
        (Some(l), Some(sp)) => format!(
            "    if (RL_UNLIKELY(rc != {})) {{\n        {}(c, rc, {});\n        if (c->pend.sp == {sp})\n            goto lp_dispatch;\n        return RL_PENDING;\n    }}",
            guest_pc(fe, crate::key_pc(ret)),
            l.elsewhere,
            guest_pc(fe, site)
        ),
        (Some(l), None) => format!(
            "    if (RL_UNLIKELY(rc != {}))\n        return {}(c, rc, {});",
            guest_pc(fe, crate::key_pc(ret)),
            l.elsewhere,
            guest_pc(fe, site)
        ),
        (None, None) if let Some(pending) = fe.call_pending() => format!(
            "    if (RL_UNLIKELY(rc) && {pending}(c, {}))\n        return RL_PENDING;",
            guest_pc(fe, crate::key_pc(ret))
        ),
        (None, _) => check.clone(),
    };
    let after = |cx: &mut Ctx<'_>, s: &mut String, call: String, to: u64, check: &str| {
        let rl = cx.reload(&cx.plan.live_at(to).without(cx.plan.kept(key)));
        let statement = match (tail_site, b.exit.flow, b.exit.next) {
            (_, Flow::Call { .. }, _) if let Some(stack) = fe.stack_calls() => Some(format!(
                "    if (RL_UNLIKELY({}(c, {})))\n        return RL_PENDING;\n    rc = {call};\n    rc = {}(c, rc, {});",
                stack.enter,
                next_expr(fe, b, &val),
                stack.leave,
                guest_pc(fe, crate::key_pc(to)),
            )),
            (None, Flow::Call { .. }, Next::Const(target)) => cx.fe.call_statement(target),
            _ => None,
        }
        .unwrap_or_else(|| format!("    rc = {call};"));
        let _ = writeln!(
            s,
            "{}{statement}\n{check}\n{}",
            Ctx::line(out_store(cx), "    "),
            Ctx::line(&rl, "    ").trim_end_matches('\n')
        );
        if s.ends_with("\n\n") {
            s.pop();
        }
        cx.dirty = cx.plan.none().clone();
    };
    if cx.clock.is_some() && matches!(b.insts.last().map(|i| &i.op), Some(Op::Sync)) {
        let original;
        let guest = if let Some(&exit) = cx.links.original.get(&key) {
            original = Block { exit, ..b.clone() };
            &original
        } else {
            b
        };
        if cx.plan.sync_shared_at(key)
            && let Next::Const(t) = b.exit.next
            && !cx.resume
            && cx
                .fe
                .preempt_clock()
                .is_none_or(|_| matches!(preempts_at(cx, b, key), Need::No | Need::Always))
        {
            // The shared slow path stores the locals as they are here, so it
            // saves this instruction's values, then goes on as this
            // instruction would after its sync point.
            // The next pc as the inline sync point passes it (the exit's
            // target, sign-extended on 32-bit MIPS), not the local key.
            let next = next_expr(cx.fe, guest, &val);
            let call = cx
                .fe
                .sync_call(guest, &next)
                .unwrap_or_else(|| format!("rl_sync(c, mem, {next})"));
            let saved = std::mem::replace(&mut cx.dirty, cx.plan.none().clone());
            let mut tail = String::new();
            if let Some(clk) = cx.fe.preempt_clock()
                && matches!(preempts_at(cx, b, key), Need::Always)
            {
                tail.push_str(&time::preempt(clk));
            }
            if loops_back(cx, b, key) {
                tail.push_str("    RL_LOOP_FENCE();\n");
            }
            let after_sync = if cx.links.original.contains_key(&key) {
                cx.region_jump(t)
            } else {
                cx.jump(t)
            };
            let _ = write!(tail, "    {after_sync}");
            cx.dirty = saved;
            // A debugger breakpoint is checked at every sync point, as on
            // the inline path (RL_E_BP): dev builds also enter the slow
            // path while one is armed, which stops at this instruction's
            // next pc and runs the sync only when the budget is spent.
            let k = cx.sync_slow.len();
            let budget = time::BUDGET;
            cx.sync_slow.push((
                format!("(RL_E_BP_STOP({next}), {budget} <= 0 ? {call} : 0)"),
                tail,
            ));
            let _ = writeln!(
                s,
                "    if (RL_UNLIKELY({budget} <= 0 || RL_E_BP_ARMED())) {{ rl_s = {k}; goto rl_sync{}; }}",
                k / SHARED_GUARDS
            );
        } else {
            let rl = cx.reload(cx.plan.exit_live(key));
            s.push_str(&time::sync(
                cx.fe,
                guest,
                &next_expr(cx.fe, guest, &val),
                out_store(cx),
                &rl,
            ));
        }
    }
    // A guessed computed jump leaves before the preemption check when a
    // direct jump to the guess would have none.
    let mut guessed = false;
    let flow = match b.exit.flow {
        Flow::Call { .. } | Flow::Return if cx.transfers(b) => Flow::Jump,
        f => f,
    };
    if let Next::Dynamic(v) = b.exit.next
        && (matches!(flow, Flow::Jump) || tail_site.is_some())
        && let Some((t, _, cond)) = cx.guess(b.pc, key)
        && (tail_site.is_none() || cx.links.guesses.contains_key(&key))
        && (t > b.pc || cx.leaf(t))
    {
        let cond = format!("{} == UINT64_C({t:#x}) && {cond}", val(v));
        let j = cx.guessed_jump(key, t);
        let _ = writeln!(s, "    if ({cond}) {{ {j} }}");
        guessed = true;
    }
    let need = match cx.fe.preempt_clock() {
        Some(_) => preempts_at(cx, b, key),
        None => Need::No,
    };
    if let (Some(clk), Some(when)) = (cx.fe.preempt_clock(), need.cond()) {
        if when.is_some() && cx.resume {
            unreachable!("alternatives are not emitted in resume mode");
        }
        if let Some(w) = when {
            let _ = writeln!(s, "    if ({w}) {{");
            s.push_str(&time::preempt(clk));
            s.push_str("    }\n");
        } else if cx.resume {
            let _ = write!(
                s,
                "    if (RL_UNLIKELY(rl_time_spent(&{clk}))) {{\n{}        c->pc = {};\n        RL_MUSTTAIL return {}(c, mem);\n    }}\n",
                Ctx::line(out_store(cx), "        "),
                next_expr(cx.fe, b, &val),
                cx.fe.preempt_resume_fn()
            );
        } else {
            s.push_str(&time::preempt(clk));
        }
    }
    if loops_back(cx, b, key) {
        s.push_str("    RL_LOOP_FENCE();\n");
    }
    if matches!(flow, Flow::Return | Flow::Jump)
        && let Some(ft) = b.fall_through()
        && cx.inside(ft.addr)
    {
        let c = val(ft.cond);
        let test = if ft.when { c } else { format!("!({c})") };
        let _ = writeln!(s, "    if ({test}) {{ {} }}", cx.jump(ft.addr));
    }
    match flow {
        Flow::Return if let Some(&(ret, site)) = cx.links.returns.get(&key) => {
            let link = cx
                .link
                .expect("a checked region return requires a return link");
            let to = next_expr(fe, b, &val);
            let _ = writeln!(
                s,
                "    if (RL_UNLIKELY({to} != {})) {{\n{}        return {}(c, {to}, {});\n    }}",
                guest_pc(fe, crate::key_pc(ret)),
                Ctx::line(out_store(cx), "        "),
                link.elsewhere,
                guest_pc(fe, site),
            );
            let _ = writeln!(s, "    {}", cx.region_jump(ret));
        }
        Flow::Return => {
            s.push_str(&Ctx::line(&cx.store_return(&cx.dirty), "    "));
            let _ = match cx.link {
                Some(_) => writeln!(s, "    return {};", next_expr(cx.fe, b, &val)),
                None if let Some(stack) = fe.stack_calls() => writeln!(
                    s,
                    "    return {}(c, {});",
                    stack.returned,
                    next_expr(fe, b, &val)
                ),
                None => writeln!(s, "    return RL_OK;"),
            };
        }
        Flow::Call { ret } => {
            // A function of a trampoline-mode emit switches on `c->pc`.
            let host = cx.host_calls;
            let pc = |t: &str, call: String| {
                if host {
                    format!("(c->pc = {t}, {call})")
                } else {
                    call
                }
            };
            let call = match b.exit.next {
                Next::Const(t) if let Some(target) = cx.targets.get(&t) => {
                    cx.callees.insert(t);
                    pc(
                        &format!("UINT64_C({t:#x})"),
                        format!("{}(c, mem)", target.name),
                    )
                }
                Next::Const(t) if tail_site.is_some() => {
                    tail_dispatch(&guest_pc(fe, t), &guest_pc(fe, b.pc))
                }
                Next::Const(t) => format!("rl_indirect(c, {})(c, mem)", guest_pc(fe, t)),
                Next::Dynamic(v) => {
                    let x = val(v);
                    let fallback = if tail_site.is_some() {
                        tail_dispatch(&x, &guest_pc(fe, b.pc))
                    } else {
                        format!("rl_indirect(c, {x})(c, mem)")
                    };
                    match cx.guess(b.pc, key) {
                        Some((t, _, cond)) if let Some(&edge) = cx.links.guesses.get(&key) => {
                            if !guessed {
                                let _ = writeln!(
                                    s,
                                    "    if ({x} == UINT64_C({t:#x}) && {cond}) {{ {} }}",
                                    cx.region_jump(edge)
                                );
                            }
                            fallback
                        }
                        Some((t, name, cond)) => {
                            let call = format!(
                                "{x} == UINT64_C({t:#x}) && {cond} ? {} : {fallback}",
                                pc(&x, format!("{name}(c, mem)"))
                            );
                            cx.callees.insert(t);
                            call
                        }
                        None => fallback,
                    }
                }
                Next::Select { .. } => return Err((raw, "a conditional call".into())),
            };
            if tail_site.is_some() {
                s.push_str("    rl_fn rl_j_;\n");
            }
            after(cx, &mut s, call, ret, &returned(ret));
            let _ = writeln!(s, "    {}", cx.jump_after_work_change(ret));
        }
        Flow::Trap(code) => {
            let Next::Const(t) = b.exit.next else {
                return Err((raw, "a trap with a computed resume".into()));
            };
            let trap = cx.fe.trap(code);
            after(cx, &mut s, trap, t, &check);
            let _ = writeln!(s, "    {}", cx.jump_after_work_change(t));
        }
        Flow::Jump => match b.exit.next {
            Next::Const(t) => {
                let j = if cx.links.external.contains(&key) {
                    cx.jump_external(t)
                } else if cx.links.original.contains_key(&key) {
                    cx.region_jump(t)
                } else {
                    cx.jump(t)
                };
                let _ = writeln!(s, "    {j}");
            }
            Next::Select {
                cond,
                taken,
                not_taken,
            } => {
                let (jt, jn) = (cx.jump(taken), cx.jump(not_taken));
                let _ = writeln!(s, "    if ({}) {{ {jt} }}\n    {jn}", val(cond));
            }
            Next::Dynamic(v) => {
                let known: Vec<u64> =
                    cx.f.tables
                        .get(&b.pc)
                        .map(|t| t.iter().copied().filter(|t| cx.inside(*t)).collect())
                        .unwrap_or_default();
                if !known.is_empty() {
                    let _ = writeln!(s, "    switch ({}) {{", val(v));
                    for t in known.iter().collect::<BTreeSet<_>>() {
                        let _ = writeln!(s, "    case UINT64_C({t:#x}): {}", cx.jump(*t));
                    }
                    s.push_str("    default: break;\n    }\n");
                }
                if let Some((t, _, cond)) = cx.guess(b.pc, key).filter(|_| !guessed) {
                    let cond = format!("{} == UINT64_C({t:#x}) && {cond}", val(v));
                    let j = cx.guessed_jump(key, t);
                    let _ = writeln!(s, "    if ({cond}) {{ {j} }}");
                }
                if b.exit.flow == Flow::Jump
                    && let Some(targets) = cx
                        .opts
                        .jump_fallbacks
                        .get(&cx.f.entry)
                        .and_then(|sites| sites.get(&b.pc))
                {
                    s.push_str(&Ctx::line(out_store(cx), "    "));
                    let _ = writeln!(
                        s,
                        "    {{\n        rl_fn rl_found = rl_jump_find(c, {});\n        if (rl_found) {{ RL_MUSTTAIL return rl_found(c, mem); }}",
                        val(v)
                    );
                    for (target, name) in targets {
                        let _ = writeln!(
                            s,
                            "        if (c->pc == {}) {{ RL_LIFTED({name}); RL_MUSTTAIL return {name}(c, mem); }}",
                            guest_pc(fe, *target)
                        );
                    }
                    let _ = writeln!(
                        s,
                        "        c->pend.pc = {};\n        RL_MUSTTAIL return rl_dispatch_jump_miss(c, mem);\n    }}",
                        guest_pc(fe, b.pc)
                    );
                    return Ok(s);
                }
                let _ = writeln!(
                    s,
                    "{}    {}({}, {});",
                    Ctx::line(out_store(cx), "    "),
                    if matches!(b.exit.flow, Flow::Call { .. }) {
                        "RL_CALL"
                    } else {
                        "RL_JUMP"
                    },
                    val(v),
                    guest_pc(fe, b.pc)
                );
            }
        },
    }
    Ok(s)
}

/// The non-tail equivalent of `RL_JUMP`, so a region can return to its
/// in-piece continuation. The context is stored before this expression.
fn tail_dispatch(to: &str, site: &str) -> String {
    format!(
        "((rl_j_ = rl_jump_find(c, {to})) ? rl_j_(c, mem) : (c->pend.pc = {site}, rl_dispatch_jump_miss(c, mem)))"
    )
}

// Label keys and static maps stay relative. Only materialized addresses
// (including saved PCs and sync/return destinations) need the load bias.
fn guest_pc(fe: &dyn Frontend, pc: u64) -> String {
    match fe.code_base() {
        Some(base) => format!("({base} + UINT64_C({pc:#x}))"),
        None => format!("UINT64_C({pc:#x})"),
    }
}

/// The C expression of the guest address the exit of `b` goes to.
fn next_expr(fe: &dyn Frontend, b: &Block, val: &dyn Fn(Value) -> String) -> String {
    match b.exit.next {
        Next::Const(t) => guest_pc(fe, t),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => format!(
            "({} ? {} : {})",
            val(cond),
            guest_pc(fe, taken),
            guest_pc(fe, not_taken)
        ),
        Next::Dynamic(v) => format!("(uint64_t){}", val(v)),
    }
}

/// The statements that reload the registers of `set` (of the piece's
/// locals `used`) from the context, with the budget and the hoisted guard
/// flags of the registers reloaded.
/// Decodes a loop copy only when the function actually has alternatives.
/// A plain guest address may use the same high bits as a packed key.
fn hook_key(pc: u64, alts: Option<&Expanded>) -> u64 {
    if alts.is_some() {
        crate::base_key(pc)
    } else {
        pc
    }
}

/// The calls of the hooks at `pc` ([`Options::hooks`]): the registers
/// stored before and read again after each, and for a hook that may return,
/// the frontend's return block when the hook requests it.
fn hook_calls(cx: &mut Ctx<'_>, hooks: &[crate::Hook], ret: Option<&Block>, pc: u64) -> String {
    let mut all = Regs::new(cx.fe.regs().len());
    for &r in cx.used {
        all.insert(r);
    }
    let st = Ctx::line(&cx.store(cx.plan.dirty_in(pc)), "    ");
    let rl = Ctx::line(&cx.reload(&all), "    ");
    let mut t = String::new();
    for h in hooks {
        let _ = writeln!(t, "    extern int {}(rl_ctx *, uint8_t *);", h.name);
        t.push_str(&st);
        match ret {
            Some(r) if h.may_return => {
                let saved = cx.dirty.clone();
                let mut sets = Regs::new(cx.fe.regs().len());
                for i in &r.insts {
                    if let Op::Set(reg, _) = i.op {
                        sets.insert(reg);
                    }
                }
                let body = block(cx, r, 0, pc, Some(&sets), None)
                    .unwrap_or_else(|(_, e)| format!("#error {e}\n"));
                cx.dirty = saved;
                let _ = write!(
                    t,
                    "    if (RL_UNLIKELY({}(c, mem))) {{\n{rl}{body}    }}\n",
                    h.name
                );
            }
            None if h.may_return => {
                let _ = writeln!(t, "#error \"{}: no frontend entry return\"", h.name);
            }
            _ => {
                let _ = writeln!(t, "    (void){}(c, mem);", h.name);
            }
        }
        t.push_str(&rl);
    }
    t
}

fn reload(
    fe: &dyn Frontend,
    clock: Option<&'static str>,
    hoisted: &BTreeSet<Reg>,
    used: &BTreeSet<Reg>,
    set: &Regs,
) -> String {
    let regs = fe.regs();
    let mut t = String::new();
    if let Some(clk) = clock {
        let _ = write!(t, "{} ", time::reload_budget(fe, clk));
    }
    for &r in used.iter().filter(|r| set.contains(**r)) {
        let ty = cty(regs.width(r));
        let _ = match fe.home(r) {
            Home::Field(lv) if regs.width(r).bits() == 128 => {
                write!(t, "{} = rl_e_u2v({lv}); ", reg(r))
            }
            Home::Field(lv) if regs.width(r).bits() == 64 => {
                write!(t, "{} = rl_e_ld64(&{lv}); ", reg(r))
            }
            Home::Field(lv) => write!(t, "{} = {lv}; ", reg(r)),
            Home::Flag { word, bit } => write!(t, "{} = ({ty})(({word} >> {bit}) & 1u); ", reg(r)),
        };
    }
    for &r in hoisted.iter().filter(|r| set.contains(**r)) {
        let _ = write!(t, "{} = {}; ", flag(r), fe.guard_flag(r, &reg(r)));
    }
    t.trim_end().to_string()
}

/// The entries a trampoline-mode function has besides its first: the
/// address after each call (what a return goes to), each landing pad, and
/// the address after each trap (where a signal delivered at the system call
/// resumes). Only addresses of instructions of the function count.
fn trampoline_entries(
    f: &Function<'_>,
    blocks: &BTreeMap<u64, Block>,
    resume: bool,
) -> BTreeSet<u64> {
    let mut out: BTreeSet<u64> = f.pads.iter().copied().collect();
    for b in blocks.values() {
        match (b.exit.flow, b.exit.next) {
            (Flow::Call { ret }, _) => {
                out.insert(ret);
            }
            (Flow::Trap(_), Next::Const(t)) => {
                out.insert(t);
            }
            _ => {}
        }
        if resume && resume_check(b) {
            match b.exit.next {
                Next::Const(t) => {
                    out.insert(t);
                }
                Next::Select {
                    taken, not_taken, ..
                } => out.extend([taken, not_taken]),
                Next::Dynamic(_) => {
                    out.extend(f.tables.get(&b.pc).into_iter().flatten().copied());
                }
            }
        }
    }
    out.retain(|pc| *pc != f.entry && f.insts.contains_key(pc));
    out
}
