//! Lifting AVM2 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/avm2/sail/avm2.sail`, `cpus/avm2/gen`).
//!
//! One instruction is one block over the register file of its method's
//! register window ([`regs`]): slot `i < num_locals` is local `i`, stack
//! depth `d` is slot `num_locals + d`, scope depth `s` is slot
//! `num_locals + max_stack + s`, each an 8-bit tag and a 64-bit payload
//! (the value encoding of `es.sail`). The verifier fixes the stack and
//! scope heights before every instruction, so pushes, pops and scope
//! pushes are writes of slots known at lift time.
//!
//! Every block of a method has an address, a [`Site`]: the instruction at
//! byte `o` of a body is at the body's base address plus `o`, and the
//! other blocks carry a kind in the high bits. A branch's target is
//! computed from the instruction's address; a lookupswitch runs its
//! template and then the case template once per case-table entry. A
//! return writes its value to slot 0 and exits with [`Flow::Return`].
//!
//! Operands of tags the model does not compute on (and domain memory out
//! of bounds) leave the instruction's block through a guard with
//! [`TRAP_SLOW`], before any effect; execution continues at the
//! instruction's slow block ([`Site::Slow`], the block's address with
//! [`SLOW`] set), lifted from the same templates with the primitive called
//! and every other effect dropped. The object-model instructions call
//! their `rl_avm2_*` primitive in their own block.
//!
//! Every primitive returns a status ([`RL_OK`], [`RL_PENDING`], and for a
//! branch's slow primitive [`RL_TAKEN`]). On [`RL_PENDING`] the block goes
//! to the exception dispatch of its instruction: the handlers of the
//! exception table that cover the instruction's offset (and are reachable),
//! in table order, one [`Site::Dispatch`] block each, asking the runtime
//! with `rl_avm2_catch_match(handler)` whether the pending exception
//! matches; the first that does goes to the [`Site::Catch`] block of its
//! target, which moves the exception to stack slot 0 with
//! `rl_avm2_take_exception(slot)` and enters the handler (stack height 1,
//! scope height 0, as the verifier gives it). When none matches, or no
//! handler covers the instruction, control goes to [`Site::Unwind`], which
//! returns with the exception still pending.

mod generated;
pub mod regs;
mod rt;

use core::fmt;
use std::collections::BTreeMap;

use relift_ir::{Block, Builder, CmpOp, Exit, Flow, Next, RegFile, Width};

use crate::{DecodeError, Module, Verified};

pub(crate) use rt::St;
use rt::{Frame, Mode};
pub use rt::{RL_OK, RL_PENDING, RL_TAKEN, TRAP_SLOW};

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// A template group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Group {
    /// An instruction, by its opcode byte.
    Base = 0,
    /// One entry of a lookupswitch's case table.
    Case = 1,
}

/// The template of opcode `op`, or the case template.
pub(crate) fn template(g: Group, op: u8) -> Option<GenFn> {
    let key = match g {
        Group::Base => op,
        Group::Case => 0,
    };
    generated::template(g as u8, key)
}

/// Whether the opcode `op` has a generated template.
pub fn has_template(op: u8) -> bool {
    template(Group::Base, op).is_some()
}

/// A builder over no state, for the templates when they only decode.
pub(crate) fn builder() -> Builder {
    static NONE: &[relift_ir::RegDecl] = &[];
    Builder::new(RegFile::new("avm2", NONE), Width::W64, 0)
}

/// Runs template `t` on `word`.
pub(crate) fn run(t: GenFn, word: u32, b: &mut Builder, st: &mut St) {
    match t(word, b, st) {
        Ok(()) => {}
        Err(e) => match e {},
    }
}

/// The bit of a slow block's address: the instruction's address with it
/// set.
pub const SLOW: u64 = 1 << 63;

const KIND: u32 = 56;
const STEP: u32 = 48;
const LOW: u64 = (1 << STEP) - 1;

/// Where a block of a method sits; [`Site::address`] gives its address
/// from the body's base address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Site {
    /// The instruction at this byte offset.
    Insn(u32),
    /// The slow block of the instruction at this byte offset.
    Slow(u32),
    /// Step `step` of the exception dispatch of the instructions whose
    /// covering handlers are those of the instruction at byte offset `key`
    /// (the first instruction with that list).
    Dispatch {
        /// The offset naming the handler list.
        key: u32,
        /// The position in the list.
        step: u8,
    },
    /// The entry of the handler code at this byte offset.
    Catch(u32),
    /// The method's return with an exception pending.
    Unwind,
}

impl Site {
    /// The address of the site in a body at `base` (below 2^48).
    pub fn address(self, base: u64) -> u64 {
        let at = |o: u32| base.wrapping_add(u64::from(o)) & LOW;
        match self {
            Site::Insn(o) => at(o),
            Site::Slow(o) => at(o) | SLOW,
            Site::Dispatch { key, step } => at(key) | (1 << KIND) | (u64::from(step) << STEP),
            Site::Catch(o) => at(o) | (2 << KIND),
            Site::Unwind => (3 << KIND) | (base & LOW),
        }
    }

    /// The site at `addr` in a body at `base`.
    pub fn of(addr: u64, base: u64) -> Option<Site> {
        let off = u32::try_from((addr & LOW).wrapping_sub(base & LOW) & LOW).ok();
        let kind = (addr >> KIND) & 0x7f;
        let step = ((addr >> STEP) & 0xff) as u8;
        Some(match (addr & SLOW != 0, kind) {
            (false, 0) if step == 0 => Site::Insn(off?),
            (true, 0) if step == 0 => Site::Slow(off?),
            (false, 1) => Site::Dispatch { key: off?, step },
            (false, 2) if step == 0 => Site::Catch(off?),
            (false, 3) if step == 0 => Site::Unwind,
            _ => return None,
        })
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No verified instruction has that index, or it does not decode.
    Decode(DecodeError),
    /// The instruction (by name) has no semantics in the model.
    NotYet(&'static str),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::NotYet(name) => write!(f, "{name} has no semantics in the model"),
            LiftError::Unsupported(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

/// One lifted instruction.
pub struct Lifted {
    /// The instruction's block.
    pub block: Block,
    /// The instruction length in bytes.
    pub len: u32,
    /// The runtime primitive of the slow path and its arguments, when the
    /// instruction has one.
    pub slow: Option<(&'static str, Vec<u32>)>,
    /// The slow block, at [`Site::Slow`], with the slow path.
    pub slow_block: Option<Block>,
    /// The runtime primitive the instruction's block calls and its
    /// arguments, when it calls one.
    pub prim: Option<(&'static str, Vec<u32>)>,
}

/// The handlers of `v` that cover byte `offset` and are reachable, in
/// table order: the exception dispatch of an instruction there.
pub fn covering(v: &Verified, offset: u32) -> Vec<usize> {
    v.handlers
        .iter()
        .enumerate()
        .filter(|(_, h)| h.entry.is_some() && h.from <= offset && offset < h.to)
        .map(|(i, _)| i)
        .collect()
}

/// Where an exception raised by the instruction at `offset` goes.
fn raise_site(v: &Verified, offset: u32) -> Site {
    let list = covering(v, offset);
    if list.is_empty() {
        return Site::Unwind;
    }
    let key = v
        .instructions
        .iter()
        .map(|i| i.offset)
        .find(|o| covering(v, *o) == list)
        .unwrap_or(offset);
    Site::Dispatch { key, step: 0 }
}

/// Lifts verified instruction `index` of body `body` of `module`, whose
/// code starts at address `base`.
///
/// # Errors
///
/// The instruction is not there or does not decode, its semantics are not
/// in the model, or the templates cannot express it.
pub fn lift(
    module: &Module,
    body: usize,
    v: &Verified,
    index: usize,
    base: u64,
) -> Result<Lifted, LiftError> {
    let ins = v
        .instructions
        .get(index)
        .ok_or(LiftError::Decode(DecodeError::Empty))?;
    let code = &module
        .bodies()
        .get(body)
        .ok_or(LiftError::Decode(DecodeError::Empty))?
        .code;
    let slots = v.num_locals + v.max_stack + v.scope_limit;
    if slots > regs::MAX_SLOTS {
        return Err(LiftError::Unsupported("a register window this large"));
    }
    let at = ins.offset as usize;
    let op = *code.get(at).ok_or(LiftError::Decode(DecodeError::Empty))?;
    let t = template(Group::Base, op).ok_or(LiftError::Decode(DecodeError::Undefined(op)))?;
    let frame = Frame {
        pool: &module.abc().constant_pool,
        slots,
        sp: v.num_locals + ins.stack_in,
        scope_base: v.num_locals + v.max_stack,
        scope_depth: ins.scope_in,
    };
    let pc = Site::Insn(ins.offset).address(base);
    let raised = raise_site(v, ins.offset).address(base);
    let one = |mode: Mode| -> Result<(Block, St<'_>), LiftError> {
        let addr = match mode {
            Mode::Fast => pc,
            Mode::Slow => pc | SLOW,
        };
        let mut b = Builder::new(regs::window(slots), Width::W64, addr);
        let mut st = St::with_mode(code, at, Some(frame), mode);
        run(t, u32::from(op), &mut b, &mut st);
        let name = st
            .name
            .ok_or(LiftError::Decode(DecodeError::Undefined(op)))?;
        if st.not_yet {
            return Err(LiftError::NotYet(name));
        }
        let len = st
            .len
            .ok_or(LiftError::Decode(DecodeError::Undefined(op)))? as u32;
        if let Some((count, cb)) = st.cases {
            let case = template(Group::Case, 0).ok_or(LiftError::Unsupported(
                "a lookupswitch without case template",
            ))?;
            st.enter_cases(cb);
            for i in 0..=count {
                run(case, i as u32, &mut b, &mut st);
            }
        }
        let (next, flow) = st
            .finish(&mut b, pc, len, raised)
            .map_err(LiftError::Unsupported)?;
        Ok((b.finish(len, Exit { next, flow }), st))
    };
    let (block, mut st) = one(Mode::Fast)?;
    let len = block.len;
    let slow = st.slow.take();
    let prim = st.prim.take();
    let slow_block = match slow {
        Some(_) => Some(one(Mode::Slow)?.0),
        None => None,
    };
    Ok(Lifted {
        block,
        len,
        slow,
        slow_block,
        prim,
    })
}

/// Lifts the exception dispatch of body `v` at `base`: the
/// [`Site::Dispatch`] steps of every handler list an instruction has, the
/// [`Site::Catch`] entry of every reachable handler and [`Site::Unwind`].
///
/// # Errors
///
/// A handler list longer than 256 entries, or a window too large.
pub fn lift_handlers(v: &Verified, base: u64) -> Result<BTreeMap<u64, Block>, LiftError> {
    let slots = v.num_locals + v.max_stack + v.scope_limit;
    if slots > regs::MAX_SLOTS {
        return Err(LiftError::Unsupported("a register window this large"));
    }
    let file = || regs::window(slots);
    let mut out = BTreeMap::new();
    for ins in &v.instructions {
        let Site::Dispatch { key, .. } = raise_site(v, ins.offset) else {
            continue;
        };
        if key != ins.offset {
            continue;
        }
        let list = covering(v, key);
        if list.len() > 256 {
            return Err(LiftError::Unsupported("more than 256 covering handlers"));
        }
        for (k, &h) in list.iter().enumerate() {
            let pc = Site::Dispatch { key, step: k as u8 }.address(base);
            let mut b = Builder::new(file(), Width::W64, pc);
            let i = b.konst(Width::W32, h as u128);
            let s = b.intrinsic("rl_avm2_catch_match", &[i], Some(Width::W32));
            let zero = b.konst(Width::W32, 0);
            let cond = b.cmp(CmpOp::Ne, s, zero);
            let not_taken = match list.get(k + 1) {
                Some(_) => Site::Dispatch {
                    key,
                    step: k as u8 + 1,
                },
                None => Site::Unwind,
            };
            let next = Next::Select {
                cond,
                taken: Site::Catch(v.handlers[h].target).address(base),
                not_taken: not_taken.address(base),
            };
            out.insert(
                pc,
                b.finish(
                    0,
                    Exit {
                        next,
                        flow: Flow::Jump,
                    },
                ),
            );
        }
    }
    for h in v.handlers.iter().filter(|h| h.entry.is_some()) {
        let pc = Site::Catch(h.target).address(base);
        let mut b = Builder::new(file(), Width::W64, pc);
        let slot = b.konst(Width::W32, u128::from(v.stack_slot(0)));
        b.intrinsic("rl_avm2_take_exception", &[slot], None);
        out.insert(pc, b.jump(0, Site::Insn(h.target).address(base)));
    }
    let pc = Site::Unwind.address(base);
    let b = Builder::new(file(), Width::W64, pc);
    out.insert(
        pc,
        b.finish(
            0,
            Exit {
                next: Next::Const(0),
                flow: Flow::Return,
            },
        ),
    );
    Ok(out)
}

/// Lifts every block of body `body`: each verified instruction, its slow
/// block, and the exception dispatch, by address.
///
/// # Errors
///
/// The first instruction that does not lift, by index, and why.
pub fn lift_body(
    module: &Module,
    body: usize,
    v: &Verified,
    base: u64,
) -> Result<BTreeMap<u64, Block>, (Option<usize>, LiftError)> {
    let mut out = lift_handlers(v, base).map_err(|e| (None, e))?;
    for i in 0..v.instructions.len() {
        let l = lift(module, body, v, i, base).map_err(|e| (Some(i), e))?;
        if let Some(s) = l.slow_block {
            out.insert(s.pc, s);
        }
        out.insert(l.block.pc, l.block);
    }
    Ok(out)
}
