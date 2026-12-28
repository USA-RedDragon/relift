//! Jump tables: the targets of a computed jump found by running the code
//! before it in the IR interpreter, once per index value.
//!
//! The shape is a bounds check (a comparison and a conditional branch that
//! falls through or branches to the body), then straight-line code that loads from the table and computes the target, and
//! the jump. Walking back from the jump over instructions that fall through
//! into each other finds the conditional branch; the code between them is
//! the body. It may store only to stack slots; those, and every other block
//! the jump target does not depend on, are left out when it runs.
//! Each register the body reads before writing it, and that the
//! constant propagation does not know, is a candidate index. For a
//! candidate, the check (the instructions before the branch back to the one
//! that last writes the candidate, at most [`CMP_BACK`]) runs with the
//! candidate set to 0, 1, 2 and so on; while the branch keeps to the body,
//! the body runs with the same value over the module's own bytes and its
//! jump target is one table entry. Of the candidates for which every
//! in-bound index gives a code address, the one with the most distinct
//! targets wins. A check that reads a copy of the candidate instead (another
//! register that the straight-line code before the check, at most
//! [`COPY_BACK`] instructions, fills from the same value) runs with that copy
//! set to the index. A body run from a later block (no check found) takes
//! no candidate whose last write, in a block left out before it, loads: that value is a
//! table entry, not an index, and its range is only its width.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::sync::Arc;

use relift_guest::{Frontend, Module, SectionKind};
use relift_ir::interp::{self, Fault, GuestMemory, NoDevices, State};
use relift_ir::{Block, Flow, IoKind, Next, Op, Reg, Value};

use crate::consts;

pub(crate) mod continuations;
mod tail;

/// The most instructions between the conditional branch and the jump.
const RUN_BACK: usize = 32;
/// The most instructions before the conditional branch in the check.
const CMP_BACK: usize = 4;
/// The most instructions the check skips over because they do not touch
/// what it reads (the stores a compiler schedules between a compare and its
/// branch).
const SKIP_BACK: usize = 24;
/// The most instructions before the check searched for the copies that give
/// the check's register and the candidate the same value.
const COPY_BACK: usize = 48;
/// The largest table.
const MAX_ENTRIES: u64 = 4096;

fn falls_into(b: &Block, next: u64) -> bool {
    match (b.exit.flow, b.exit.next) {
        (Flow::Jump, Next::Const(t)) => t == next,
        (
            Flow::Jump,
            Next::Select {
                taken, not_taken, ..
            },
        ) => taken == next || not_taken == next,
        // A conditional return or computed jump (PowerPC bgtlr, bnectr)
        // continues at its constant arm when its condition picks it.
        _ => b.fall_through().is_some_and(|f| f.addr == next),
    }
}

/// Whether `b` ends in a conditional branch: a select of two successors, or
/// a conditional return or jump with a fall-through.
fn is_conditional(b: &Block) -> bool {
    matches!(b.exit.next, Next::Select { .. }) || b.fall_through().is_some()
}

fn writes(b: &Block, r: Reg) -> bool {
    b.insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(x, _) if x == r))
}

/// The registers `b` reads whose value something uses: a lifted instruction
/// may read a register for a check that folds away, which feeds nothing.
fn live_reads(b: &Block) -> impl Iterator<Item = Reg> + '_ {
    let mut used = vec![false; b.insts.len()];
    for i in &b.insts {
        for v in i.op.operands() {
            used[v.index()] = true;
        }
    }
    match b.exit.next {
        Next::Dynamic(v) | Next::Select { cond: v, .. } => used[v.index()] = true,
        Next::Const(_) => {}
    }
    b.insts
        .iter()
        .enumerate()
        .filter_map(move |(n, i)| match i.op {
            Op::Get(r) if used[n] => Some(r),
            _ => None,
        })
}

fn has_memory(b: &Block) -> bool {
    b.insts.iter().any(|i| {
        matches!(
            i.op,
            Op::Store { .. } | Op::StoreExclusive { .. } | Op::LoadExclusive { .. }
        )
    })
}

/// Where the run puts a 64-bit frame register of [`frame_base`], so its
/// slots read from [`Image::frame`]: far from any module. A narrower one
/// sits at the middle of its range ([`frame_at`]). Its low 32 bits are
/// 0xE0000000, where a 32-bit guest lifted with 64-bit registers (PowerPC)
/// truncates its frame addresses to, with room below for the frame.
const FRAME: u64 = 1 << 62 | 0xE000_0000;

/// Where [`slot_index`] puts a 64-bit frame register: a canonical address
/// (bits 63 to 47 equal), so x86-64's canonical-address check on the bound
/// check's memory operand passes; [`FRAME`] is not canonical, and that
/// check stopped the run before its compare. Below 2^47, far from modules.
const SLOT_FRAME: u64 = 0x7000_0000_0000;

/// Where the run puts a frame register of `bits`, and the mask its addresses
/// wrap at.
fn frame_at(bits: u32) -> (u64, u64) {
    if bits >= 64 {
        (FRAME, u64::MAX)
    } else {
        (1 << (bits - 1), (1 << bits) - 1)
    }
}

/// The module's bytes, read in place: table code only loads (the body is
/// refused when it stores), so a write faults rather than copying the image.
/// Reads at `frame_at` plus an offset (wrapping at `mask`) give the frame
/// slot there.
struct Image<'a> {
    module: &'a Module,
    immutable_only: bool,
    frame: BTreeMap<u64, Vec<u8>>,
    frame_at: u64,
    mask: u64,
    fe: &'a dyn Frontend,
}

impl GuestMemory for Image<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let fault = Fault {
            addr,
            size: u32::try_from(buf.len()).unwrap_or(u32::MAX),
            write: false,
        };
        let at = addr.wrapping_sub(self.frame_at) & self.mask;
        // A guest that truncates its addresses to 32 bits (PowerPC's are
        // 64-bit registers) reaches the frame at its low 32 bits.
        // The 32-bit difference, sign-extended as the slots' offsets are.
        let at32 = (addr <= u64::from(u32::MAX))
            .then(|| i64::from(addr.wrapping_sub(self.frame_at) as u32 as i32) as u64);
        for at in std::iter::once(at).chain(at32) {
            if let Some((&off, slot)) = self.frame.range(..=at).next_back()
                && let Some(src) = usize::try_from(at - off)
                    .ok()
                    .and_then(|k| slot.get(k..k.checked_add(buf.len())?))
            {
                buf.copy_from_slice(src);
                return Ok(());
            }
        }
        let address = self.fe.analysis_address(addr, self.module.base);
        if self.immutable_only
            && !self.module.sections.iter().any(|s| {
                matches!(
                    s.kind,
                    SectionKind::Code | SectionKind::ReadOnly | SectionKind::PackedReadOnly(_)
                ) && address.checked_sub(s.addr).is_some_and(|offset| {
                    s.size
                        .checked_sub(buf.len() as u64)
                        .is_some_and(|end| offset <= end)
                })
            })
        {
            return Err(fault);
        }
        let src = self
            .module
            .bytes_at(address)
            .and_then(|bytes| bytes.get(..buf.len()))
            .ok_or(fault)?;
        buf.copy_from_slice(src);
        Ok(())
    }

    fn write(&mut self, _addr: u64, _data: &[u8]) -> Result<(), Fault> {
        // A store in a bound check's branch delay slot (a spill the compiler
        // scheduled there) does not feed the jump: it is dropped, the run goes on.
        Ok(())
    }
}

/// The intrinsics a table run evaluates: the ones the frontend answers for
/// analysis ([`Frontend::analysis_intrinsic`]); any other stops the run.
struct Answers<'f>(&'f dyn Frontend);

impl interp::Intrinsics for Answers<'_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, interp::Error> {
        self.0
            .analysis_intrinsic(name, args)
            .ok_or(interp::Error::UnknownIntrinsic(name))
    }
}

/// Runs `blocks` in order from `state` whether or not they follow each
/// other (the check, with independent instructions left out); the address
/// after the last one, or `None` when an instruction faults.
fn run_seq(
    blocks: &[Arc<Block>],
    state: &mut State,
    mem: &mut Image<'_>,
    fe: &dyn Frontend,
) -> Option<u64> {
    let mut next = None;
    for b in blocks {
        next = Some(
            interp::run_verified(b, state, mem, &mut Answers(fe), &mut NoDevices)
                .ok()?
                .next,
        );
    }
    next
}

/// The registers `blocks`, run in order, read before writing them.
fn reads(blocks: &[Arc<Block>]) -> BTreeSet<Reg> {
    let mut read = BTreeSet::new();
    let mut written = BTreeSet::new();
    for b in blocks {
        for x in live_reads(b) {
            if !written.contains(&x) {
                read.insert(x);
            }
        }
        for i in &b.insts {
            if let Op::Set(x, _) = i.op {
                written.insert(x);
            }
        }
    }
    read
}

/// Whether registers `a` and `b` hold the same value after `window` runs in
/// order: the blocks that write them, and what those read, are run twice from
/// unrelated register values and must give equal results both times. The walk
/// back stops once both come from one register (a copy of a loaded value,
/// `movzx ecx, [eax]; mov esi, ecx`); a window block before that point that
/// loads or touches memory makes it false.
fn same_value(
    window: &[Arc<Block>],
    a: Reg,
    b: Reg,
    mem: &mut Image<'_>,
    fe: &dyn Frontend,
) -> bool {
    let mut needed: BTreeSet<Reg> = [a, b].into_iter().collect();
    let mut kept = Vec::new();
    for blk in window.iter().rev() {
        let sets: BTreeSet<Reg> = blk
            .insts
            .iter()
            .filter_map(|i| match i.op {
                Op::Set(x, _) => Some(x),
                _ => None,
            })
            .collect();
        if sets.is_disjoint(&needed) {
            continue;
        }
        if has_memory(blk) || blk.insts.iter().any(|i| matches!(i.op, Op::Load { .. })) {
            return false;
        }
        needed.retain(|r| !sets.contains(r));
        needed.extend(reads(std::slice::from_ref(blk)));
        kept.insert(0, blk.clone());
        if needed.len() == 1 {
            break;
        }
    }
    if kept.is_empty() {
        return false;
    }
    let regs = &kept[0].regs;
    for seed in [0x9e37_79b9_7f4a_7c15u64, 0xc2b2_ae3d_27d4_eb4f] {
        let mut st = State::new(regs.len());
        let mut x = seed;
        for (i, v) in st.regs.iter_mut().enumerate() {
            x = x
                .wrapping_mul(6_364_136_223_846_793_005)
                .wrapping_add(1_442_695_040_888_963_407);
            let bits = regs.width(Reg(u16::try_from(i).unwrap_or(u16::MAX))).bits();
            let full = (u128::from(x) << 64) | u128::from(x.rotate_left(29));
            *v = if bits >= 128 {
                full
            } else {
                full & ((1u128 << bits) - 1)
            };
        }
        if run_seq(&kept, &mut st, mem, fe).is_none() || st.regs[a.index()] != st.regs[b.index()] {
            return false;
        }
    }
    true
}

/// Whether every store in `b` writes at an address made only of the stack
/// pointer `sp` and constants: a stack slot, never the table.
fn stores_to_stack(b: &Block, stack: &BTreeSet<Reg>) -> bool {
    fn from_stack(b: &Block, v: Value, stack: &BTreeSet<Reg>) -> bool {
        match &b.insts[v.index()].op {
            Op::Get(r) => stack.contains(r),
            Op::Const(_) => true,
            Op::Bin(_, x, y) => from_stack(b, *x, stack) && from_stack(b, *y, stack),
            Op::Ext(_, x) | Op::Extract(x, _) => from_stack(b, *x, stack),
            _ => false,
        }
    }
    b.insts.iter().all(|i| match i.op {
        Op::Store { addr, .. } => from_stack(b, addr, stack),
        _ => true,
    })
}

/// The registers `stores_to_stack` takes as the stack at the block `b`: the stack pointer, and the
/// frame pointers constant propagation found copied from it.
fn stack_of(known: &Known<'_>, sp: Option<Reg>, b: &Block) -> BTreeSet<Reg> {
    let mut s = (known.stack_regs)(b.pc);
    s.extend(sp);
    s
}

/// The blocks of `body` the jump at its end depends on, in order: a block
/// whose writes no later kept block reads (a load the compiler scheduled
/// into the body for later code) is left out, so it cannot fault the run.
fn slice(body: &[Arc<Block>]) -> Vec<Arc<Block>> {
    let Some((jump, rest)) = body.split_last() else {
        return Vec::new();
    };
    let mut needed = reads(std::slice::from_ref(jump));
    let mut keep = vec![jump.clone()];
    for b in rest.iter().rev() {
        let sets: BTreeSet<Reg> = b
            .insts
            .iter()
            .filter_map(|i| match i.op {
                Op::Set(x, _) => Some(x),
                _ => None,
            })
            .collect();
        if sets.iter().any(|x| needed.contains(x)) {
            needed.retain(|x| !sets.contains(x));
            needed.extend(reads(std::slice::from_ref(b)));
            keep.push(b.clone());
        }
    }
    keep.reverse();
    keep
}

/// What the constant propagation knows of a function, for [`resolve`].
pub(crate) struct Known<'a> {
    pub(crate) copied: Option<&'a std::cell::Cell<bool>>,
    /// An entry with incoming state not represented by the predecessor list.
    pub(crate) external: &'a dyn Fn(u64) -> bool,
    /// The registers that point into the stack at an address: the stack pointer and the frame
    /// pointers copied from it.
    pub(crate) stack_regs: &'a dyn Fn(u64) -> BTreeSet<Reg>,
    /// The registers known to be constant at an address.
    pub(crate) regs: &'a dyn Fn(u64) -> HashMap<Reg, u128>,
    /// The registers with a proven upper bound at an address
    /// ([`crate::ranges::in_states`]).
    pub(crate) bounds: &'a dyn Fn(u64) -> HashMap<Reg, u128>,
    /// The constant frame slots of a register when an address starts
    /// ([`consts::frame_slots`], and [`consts::stack_frames`] for the stack
    /// pointer).
    pub(crate) frame: &'a dyn Fn(Reg, u64) -> BTreeMap<u64, Vec<u8>>,
    /// The frontend that lifted the function: it answers the intrinsics a
    /// table run evaluates ([`Frontend::analysis_intrinsic`]).
    pub(crate) fe: &'a dyn Frontend,
    /// The live instructions that can pass control to an address: the
    /// ones the entry and pads reach, without the unreachable marker at a
    /// dead return ([`crate::dead_returns`]) falling through.
    pub(crate) preds: &'a dyn Fn(u64) -> Vec<(u64, Arc<Block>)>,
    /// Only the slots [`consts::stack_frames`] proves on the model stack, for
    /// I/O loads of kind Any (which may otherwise reach a device).
    pub(crate) stack: &'a dyn Fn(Reg, u64) -> BTreeMap<u64, Vec<u8>>,
}

/// The constant frame slots of a register at an address.
type SlotsOf<'a> = dyn Fn(Reg, u64) -> BTreeMap<u64, Vec<u8>> + 'a;

/// The register the kept body loads a constant frame slot through (a table
/// address the compiler spilled to the frame and reloads), with the slots
/// `frame` gives for it; `None` when no load of the body reads one. The
/// register must not be written earlier in the body nor known.
fn frame_base(
    body: &[Arc<Block>],
    seeds: &HashMap<Reg, u128>,
    frame: &dyn Fn(Reg, u64) -> BTreeMap<u64, Vec<u8>>,
    stack: &dyn Fn(Reg, u64) -> BTreeMap<u64, Vec<u8>>,
) -> Option<(Reg, BTreeMap<u64, Vec<u8>>)> {
    let at = body.first()?.pc;
    let mut written = BTreeSet::new();
    for b in body {
        for i in &b.insts {
            // An I/O load of kind Any counts only through slots the stack
            // propagation proved on the model stack.
            let (addr, slots_of): (_, &SlotsOf<'_>) = match i.op {
                Op::Load { addr, .. } => (addr, frame),
                Op::IoLoad {
                    addr,
                    kind: IoKind::Any,
                    ..
                } => (addr, stack),
                _ => continue,
            };
            if let Some((r, off)) = consts::base_offset(b, addr)
                && !written.contains(&r)
                && !seeds.contains_key(&r)
            {
                let slots = slots_of(r, at);
                if slots.contains_key(&off) {
                    return Some((r, slots));
                }
            }
        }
        for i in &b.insts {
            if let Op::Set(r, _) = i.op {
                written.insert(r);
            }
        }
    }
    None
}

/// The targets of the computed jump `jump` at `pc`, or `None` when it is not
/// a jump table this recognizes. `block_at` gives the instruction that
/// ends at an address (its address and block): a discovered one, or for a
/// fixed-length instruction set the one a granule before; `entering` gives the conditional branch of the function that
/// jumps to an address; `known` gives the registers known to be constant at
/// an address and the constant frame slots of a register. The body may
/// store to stack slots of `fe`'s stack pointer.
pub(crate) fn resolve(
    module: &Module,
    pc: u64,
    jump: &Block,
    block_at: &mut dyn FnMut(u64) -> Option<(u64, Arc<Block>)>,
    entering: &dyn Fn(u64) -> Option<Arc<Block>>,
    known: &Known<'_>,
) -> Option<Vec<u64>> {
    // A call right before the body may be a call that never returns, which the body follows in
    // the flow graph; the walk crosses a call only when it finds nothing without.
    resolve_with(module, pc, jump, block_at, entering, known, false)
        .or_else(|| resolve_with(module, pc, jump, block_at, entering, known, true))
}

fn resolve_with(
    module: &Module,
    pc: u64,
    jump: &Block,
    block_at: &mut dyn FnMut(u64) -> Option<(u64, Arc<Block>)>,
    entering: &dyn Fn(u64) -> Option<Arc<Block>>,
    known: &Known<'_>,
    cross: bool,
) -> Option<Vec<u64>> {
    let all = known;
    let fe = known.fe;
    let frame = known.frame;
    let stack = known.stack;
    let bounds = known.bounds;
    let known = known.regs;
    if !matches!(
        (jump.exit.flow, jump.exit.next),
        (Flow::Jump, Next::Dynamic(_))
    ) {
        return None;
    }
    let granule = fe.granule();
    let sp = fe.stack_pointer();
    let mut body = vec![Arc::new(jump.clone())];
    let mut at = pc;
    // The straight-line blocks before a call the walk crossed, and whether it did: a call the body
    // follows (arguments set, `call`, then the table load) leaves the check's register in a
    // preserved one, which the call does not change.
    let mut before_call: Vec<Arc<Block>> = Vec::new();
    let mut crossed = false;
    let mut non_stack_store = false;
    let branch = loop {
        if body.len() + before_call.len() > RUN_BACK {
            return None;
        }
        let prev = block_at(at);
        match prev {
            Some((a, b))
                if cross
                    && !crossed
                    && matches!(b.exit.flow, Flow::Call { ret } if ret == at)
                    && matches!(b.exit.next, Next::Const(_)) =>
            {
                crossed = true;
                at = a;
            }
            Some((a, b)) if falls_into(&b, at) && !is_conditional(&b) => {
                non_stack_store |= !stores_to_stack(&b, &stack_of(all, sp, &b));
                if crossed {
                    before_call.insert(0, b);
                } else {
                    body.insert(0, b);
                }
                at = a;
            }
            Some((_, b)) if falls_into(&b, at) => break Some(b),
            _ => break entering(at),
        }
    };
    // Where the bound check leaves for the body: the body's start, or past a call the walk
    // crossed, the first block after the check's branch.
    let enter = at;
    if crossed {
        // The blocks before the call run too (a table base reloaded from the frame, an index
        // scaled): what they write that the call clobbers must not be read after it.
        let preserved = fe.preserved();
        let mut clobbered = BTreeSet::new();
        for b in &before_call {
            for i in &b.insts {
                if let Op::Set(r, _) = i.op
                    && !preserved.contains(&r)
                {
                    clobbered.insert(r);
                }
            }
        }
        let mut written = BTreeSet::new();
        for b in &body {
            if live_reads(b).any(|r| clobbered.contains(&r) && !written.contains(&r)) {
                return None;
            }
            for i in &b.insts {
                if let Op::Set(r, _) = i.op {
                    written.insert(r);
                }
            }
        }
        before_call.append(&mut body);
        body = std::mem::take(&mut before_call);
    }
    let start = body[0].pc;
    // What holds after the bound check's branch holds at the body only on
    // the way in through the branch. Each other live way in (an edge into
    // body instruction k from elsewhere: a second branch, a jump that sets
    // the index) must bring the same facts: an index proven inside the
    // check's bound, and only the seeds its own state agrees on. Otherwise
    // the bound comes from the proven range at the body, or the table is
    // refused.
    // A walk that crossed a call has the call between its blocks: no edge check there.
    let foreign: Vec<(usize, u64, Arc<Block>)> = match &branch {
        Some(branch) if !crossed => body
            .iter()
            .enumerate()
            .flat_map(|(k, b)| {
                let from = if k == 0 { branch.pc } else { body[k - 1].pc };
                (all.preds)(b.pc)
                    .into_iter()
                    .filter(move |(p, _)| *p != from)
                    .map(move |(p, blk)| (k, p, blk))
            })
            .collect(),
        _ => Vec::new(),
    };
    let sliced = slice(&body);
    let body_pcs: Vec<u64> = body.iter().map(|b| b.pc).collect();
    let mut best: Option<Vec<u64>> = None;
    // One more attempt after the slices: the branch block itself runs first
    // as part of the body when it sets registers the body reads (a delay
    // slot that computes the table offset), the check then being the
    // blocks before it.
    let with_branch = branch
        .as_ref()
        .is_some_and(|b| b.insts.iter().any(|i| matches!(i.op, Op::Set(..))));
    for attempt in 0..sliced.len() + usize::from(with_branch) {
        let skip = if attempt == sliced.len() { 0 } else { attempt };
        let mut body: Vec<Arc<Block>> = sliced[skip..].to_vec();
        if attempt == sliced.len()
            && let Some(branch) = &branch
        {
            body.insert(0, branch.clone());
        }
        let at = body[0].pc;
        let mut seeds = match &branch {
            Some(branch)
                if skip == 0 && !branch.insts.iter().any(|i| matches!(i.op, Op::Set(..))) =>
            {
                let mut s = known(branch.pc);
                for (_, p, blk) in &foreign {
                    let there = known(*p);
                    s.retain(|reg, v| !writes(blk, *reg) && there.get(reg) == Some(v));
                }
                if !foreign.is_empty() {
                    for (reg, v) in known(start) {
                        s.entry(reg).or_insert(v);
                    }
                }
                s
            }
            _ if skip == 0 => known(start),
            _ => known(at),
        };
        let mut slots = BTreeMap::new();
        let (mut frame_at_, mut mask) = frame_at(64);
        if let Some((r, s)) = frame_base(&body, &seeds, frame, stack) {
            if non_stack_store {
                continue;
            }
            (frame_at_, mask) = frame_at(body[0].regs.width(r).bits().min(fe.address_bits()));
            seeds.insert(r, u128::from(frame_at_));
            slots = s;
        }
        if body
            .iter()
            .any(|b| b.insts.iter().any(|i| matches!(i.op, Op::Store { .. })))
        {
            continue;
        }
        // A register known at the body is still a candidate, after the
        // others: on the paths found so far the index may be one constant
        // (a loop counter's first value) while the rest of its range comes
        // over edges that only the table itself reaches. Such a candidate
        // takes its bound only from the check, never from the known value.
        let mut read = Vec::new();
        let mut known_read = Vec::new();
        let mut written = BTreeSet::new();
        for b in &body {
            for r in live_reads(b) {
                if !written.contains(&r)
                    && !read.contains(&r)
                    && !known_read.contains(&r)
                    && b.regs.width(r).bits() > 1
                {
                    if seeds.contains_key(&r) {
                        known_read.push(r);
                    } else {
                        read.push(r);
                    }
                }
            }
            for i in &b.insts {
                if let Op::Set(r, _) = i.op {
                    written.insert(r);
                }
            }
        }
        let mut mem = Image {
            module,
            immutable_only: non_stack_store,
            frame: slots,
            frame_at: frame_at_,
            mask,
            fe,
        };
        let slots = body[0].regs.len();
        let seeded = |seeds: &HashMap<Reg, u128>| {
            let mut st = State::new(slots);
            for (s, v) in seeds {
                st.regs[s.index()] = *v;
            }
            st
        };
        let body_base = seeded(&seeds);
        let mut st = State::new(slots);
        let reset = |st: &mut State, base: &State, r: Reg, idx: u64| {
            st.regs.copy_from_slice(&base.regs);
            st.monitor = None;
            st.regs[r.index()] = u128::from(idx);
        };
        let distinct = |t: &[u64]| t.iter().collect::<BTreeSet<_>>().len();
        let unknown = read.len();
        read.extend(known_read);
        'cand: for (ci, r) in read.into_iter().enumerate() {
            let was_known = ci >= unknown;
            if was_known && best.is_some() {
                break;
            }
            if crossed && !fe.preserved().contains(&r) {
                continue;
            }
            if sliced[..skip]
                .iter()
                .rev()
                .find(|b| writes(b, r))
                .is_some_and(|b| b.insts.iter().any(|i| matches!(i.op, Op::Load { .. })))
            {
                continue;
            }
            // The bound of the check that ends in `branch`: the first index at
            // which it no longer goes to the body.
            let mut run_check =
                |branch: &Arc<Block>, st: &mut State, mem: &mut Image<'_>| -> Option<u64> {
                    'chk: {
                        let mut check = vec![branch.clone()];
                        let mut back = branch.pc;
                        let mut skipped = 0;
                        while check.len() <= CMP_BACK && skipped <= SKIP_BACK {
                            let Some((prev, b)) = block_at(back) else {
                                break;
                            };
                            if !falls_into(&b, back)
                                || writes(&b, r)
                                || (all.external)(back)
                                || (all.preds)(back).iter().any(|(p, _)| *p != prev)
                            {
                                break;
                            }
                            let needed = reads(&check);
                            let feeds = b
                                .insts
                                .iter()
                                .any(|i| matches!(i.op, Op::Set(x, _) if needed.contains(&x)));
                            if feeds {
                                if has_memory(&b)
                                    || b.insts.iter().any(|i| matches!(i.op, Op::Load { .. }))
                                {
                                    break;
                                }
                                check.insert(0, b);
                            } else {
                                skipped += 1;
                            }
                            back = prev;
                        }
                        // A check that never reads the candidate decides the same way for
                        // every index: it leaves at index 0 (no targets) or never (more
                        // entries than the largest table). Either way the candidate fails,
                        // so skip the 4097 runs.
                        let mut tested = r;
                        if !check
                            .iter()
                            .any(|b| b.insts.iter().any(|i| matches!(i.op, Op::Get(x) if x == r)))
                        {
                            let mut window = Vec::new();
                            let mut back = check[0].pc;
                            while window.len() < COPY_BACK {
                                let Some((prev, b)) = block_at(back) else {
                                    break;
                                };
                                if !falls_into(&b, back) {
                                    break;
                                }
                                window.insert(0, b);
                                back = prev;
                            }
                            let Some(q) = reads(&check)
                                .into_iter()
                                .filter(|&q| {
                                    q != r
                                        && !seeds.contains_key(&q)
                                        && check[0].regs.width(q).bits() > 1
                                })
                                .find(|&q| same_value(&window, q, r, mem, fe))
                            else {
                                break 'chk None;
                            };
                            tested = q;
                        }
                        if !was_known
                            && bounds(at)
                                .get(&r)
                                .is_none_or(|&v| v >= u128::from(MAX_ENTRIES))
                            && check.iter().any(|cmp| tail::compares_index(cmp, tested))
                        {
                            let [cmp, edge] = check.as_slice() else {
                                break 'chk None;
                            };
                            let (reg, _, high) = tail::upper(cmp, edge, enter, 0)?;
                            break 'chk (reg == tested && high < u128::from(MAX_ENTRIES))
                                .then_some(high as u64)
                                .and_then(|n| n.checked_add(1));
                        }
                        let check_base = seeded(&known(check[0].pc));
                        let mut bound = None;
                        for idx in 0..=MAX_ENTRIES {
                            reset(st, &check_base, tested, idx);
                            let Some(after) = run_seq(&check, st, mem, fe) else {
                                break 'chk None;
                            };
                            if after != enter {
                                if !was_known
                                    && let Some(&limit) = bounds(at).get(&r)
                                    && limit < u128::from(MAX_ENTRIES)
                                {
                                    for later in idx + 1..=limit as u64 {
                                        reset(st, &check_base, tested, later);
                                        if run_seq(&check, st, mem, fe)? == enter {
                                            break 'chk None;
                                        }
                                    }
                                }
                                bound = Some(idx);
                                break;
                            }
                        }
                        bound.filter(|&n| n > 0)
                    }
                };
            // Each way into the body bounds the index: the check's branch by
            // its run, another branch into the body's first instruction by
            // its own check, any other way by the index its block brings
            // (one it does not write, known or bounded where it starts). The
            // table covers the widest; one unbounded way in leaves only the
            // proven range at the body.
            let checked = branch.as_ref().filter(|_| skip == 0).and_then(|branch| {
                let mut n = run_check(branch, &mut st, &mut mem)?;
                for (k, p, blk) in &foreign {
                    if !sliced.iter().all(|s| s.pc >= body_pcs[*k]) {
                        return None;
                    }
                    let own = (*k == 0 && matches!(blk.exit.next, Next::Select { .. }))
                        .then(|| run_check(blk, &mut st, &mut mem))
                        .flatten();
                    let brought = || {
                        (!writes(blk, r))
                            .then(|| {
                                known(*p)
                                    .get(&r)
                                    .copied()
                                    .or_else(|| bounds(*p).get(&r).copied())
                            })
                            .flatten()
                            .and_then(|v| u64::try_from(v).ok()?.checked_add(1))
                    };
                    n = n.max(own.or_else(brought)?);
                }
                (n <= MAX_ENTRIES).then_some(n)
            });
            let ranged = bounds(at)
                .get(&r)
                .and_then(|&m| u64::try_from(m).ok()?.checked_add(1))
                .filter(|&n| n <= MAX_ENTRIES);
            let copied = if checked.is_none()
                && !was_known
                && all.copied.is_some()
                && attempt == 0
                && !crossed
                && !body_pcs.iter().any(|p| (all.external)(*p))
            {
                branch
                    .as_ref()
                    .and_then(|b| {
                        if foreign.is_empty() {
                            tail::copied(all, b, enter, r)
                                .or_else(|| tail::guarded(all, enter, r))
                                .or_else(|| tail::shared(all, b, enter, r, ranged?))
                                .map(|n| 0..n)
                                .or_else(|| tail::shifted(all, enter, r))
                        } else if at == enter && foreign.iter().all(|(i, _, _)| *i == 0) {
                            tail::joined(all, enter, r, ranged?).map(|n| 0..n)
                        } else {
                            None
                        }
                    })
                    .filter(|slots| ranged.is_none_or(|m| slots.end < m))
            } else {
                None
            };
            let Some(bound) = (if was_known {
                checked
            } else {
                checked
                    .or_else(|| copied.as_ref().map(|slots| slots.end))
                    .or(ranged)
                    .or_else(|| {
                        if skip != 0
                            || crossed
                            || !foreign.is_empty()
                            || attempt == sliced.len()
                            || body_pcs.iter().any(|p| (all.external)(*p))
                        {
                            return None;
                        }
                        tail::count(
                            all,
                            branch.as_deref()?,
                            enter,
                            r,
                            bounds(at).get(&r).copied(),
                        )
                    })
            }) else {
                continue;
            };
            let mut targets = Vec::new();
            for idx in copied.clone().unwrap_or(0..bound) {
                reset(&mut st, &body_base, r, idx);
                let Some(t) = run_seq(&body, &mut st, &mut mem, fe) else {
                    continue 'cand;
                };
                if !module.is_code(t) || t % granule != 0 {
                    continue 'cand;
                }
                targets.push(t);
            }
            if best
                .as_ref()
                .is_none_or(|b| distinct(&targets) > distinct(b))
            {
                if let Some(used) = all.copied {
                    used.set(copied.is_some());
                }
                best = Some(targets);
            }
        }
        if best.is_some() {
            break;
        }
    }
    if best.is_none()
        && !non_stack_store
        && !crossed
        && let Some(branch) = &branch
    {
        best = slot_index(module, &sliced, branch, start, granule, block_at, all);
    }
    best
}

/// The targets of a jump table whose index lives in a frame slot, not a
/// register: the bound check compares the slot in memory and the body loads
/// it again (MSVC at /Od and in large functions: `cmp dword [rbp+off], n;
/// ja; movsxd rax, dword [rbp+off]; ...; jmp rax`). The slot is the
/// candidate: the frame register sits at [`frame_at`], the slot holds the
/// index, and the check and the body run as for a register index, through
/// the same [`Image::frame`] the spilled table addresses of [`frame_base`]
/// use. `None` unless the body's first frame-slot load and a load of the
/// check name the same register and offset, and every in-bound index gives
/// a code address.
fn slot_index(
    module: &Module,
    body: &[Arc<Block>],
    branch: &Arc<Block>,
    start: u64,
    granule: u64,
    block_at: &mut dyn FnMut(u64) -> Option<(u64, Arc<Block>)>,
    all: &Known<'_>,
) -> Option<Vec<u64>> {
    let known = all.regs;
    let frame = all.frame;
    let fe = all.fe;
    let mut written = BTreeSet::new();
    let mut slot = None;
    'find: for b in body {
        for i in &b.insts {
            if let Op::Load { addr, .. } = i.op
                && let Some((r, off)) = consts::base_offset(b, addr)
                && !written.contains(&r)
            {
                slot = Some((r, off));
                break 'find;
            }
            if let Op::Set(r, _) = i.op {
                written.insert(r);
            }
        }
    }
    let (r, off) = slot?;
    let loads_slot = |b: &Block| {
        b.insts.iter().any(|i| {
            matches!(i.op, Op::Load { addr, .. } if consts::base_offset(b, addr) == Some((r, off)))
        })
    };
    let mut check = vec![branch.clone()];
    let mut back = branch.pc;
    let mut skipped = 0;
    while check.len() <= CMP_BACK && skipped <= SKIP_BACK {
        let Some((prev, b)) = block_at(back) else {
            break;
        };
        if !falls_into(&b, back) || writes(&b, r) || has_memory(&b) {
            break;
        }
        let needed = reads(&check);
        if b.insts
            .iter()
            .any(|i| matches!(i.op, Op::Set(x, _) if needed.contains(&x)))
        {
            check.insert(0, b);
        } else {
            skipped += 1;
        }
        back = prev;
    }
    if !check.iter().any(|b| loads_slot(b)) {
        return None;
    }
    let width = branch.regs.width(r).bits().min(all.fe.address_bits());
    let (at, mask) = if width >= 64 {
        (SLOT_FRAME, u64::MAX)
    } else {
        frame_at(width)
    };
    let mut mem = Image {
        module,
        immutable_only: false,
        frame: frame(r, body[0].pc),
        frame_at: at,
        mask,
        fe: all.fe,
    };
    let run = |blocks: &[Arc<Block>], seeds: HashMap<Reg, u128>, idx: u64, mem: &mut Image<'_>| {
        mem.frame.insert(off & mask, idx.to_le_bytes().to_vec());
        let mut st = State::new(blocks[0].regs.len());
        for (s, v) in seeds {
            st.regs[s.index()] = v;
        }
        st.regs[r.index()] = u128::from(at);
        run_seq(blocks, &mut st, mem, fe)
    };
    let check_seeds = known(check[0].pc);
    let mut bound = None;
    for idx in 0..=MAX_ENTRIES {
        let after = run(&check, check_seeds.clone(), idx, &mut mem)?;
        if after != start {
            bound = Some(idx);
            break;
        }
    }
    let bound = bound.filter(|&n| n > 0)?;
    let body_seeds = known(body[0].pc);
    let mut targets = Vec::new();
    for idx in 0..bound {
        let t = run(body, body_seeds.clone(), idx, &mut mem)?;
        if !module.is_code(t) || t % granule != 0 {
            return None;
        }
        targets.push(t);
    }
    Some(targets)
}

#[cfg(test)]
mod tests {
    use relift_guest::Frontend;
    use relift_guest::toy::{Toy, word};

    use super::*;

    fn block(code: [u8; 4]) -> Block {
        Toy.lift(&code, BASE_PC).expect("lifts")
    }

    const BASE_PC: u64 = 0x1000;

    #[test]
    fn a_store_through_a_frame_pointer_is_a_stack_store() {
        // `st [r2], r0`: the address is register r2.
        let b = block(word(0x0b, 0, 2));
        let sp = BTreeSet::from([Reg(3)]);
        assert!(!stores_to_stack(&b, &sp));
        assert!(stores_to_stack(&b, &BTreeSet::from([Reg(2)])));
        assert!(stores_to_stack(&block(word(0x04, 0, 5)), &sp));
    }

    #[test]
    fn a_read_nothing_uses_is_not_a_live_read() {
        let mut b = block(word(0x09, 0, 1));
        let used: Vec<Reg> = live_reads(&b).collect();
        assert_eq!(used.len(), 1);
        let dead = b.insts.len();
        b.insts.push(relift_ir::Inst {
            op: Op::Get(Reg(3)),
            ..b.insts[0].clone()
        });
        assert_eq!(b.insts.len(), dead + 1);
        assert_eq!(live_reads(&b).count(), 1);
    }
}
