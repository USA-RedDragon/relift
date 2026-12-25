//! Lifting AVM2 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/avm2/sail/avm2.sail`, `cpus/avm2/gen`).
//!
//! One instruction is one block over the register file of its method's
//! register window ([`regs`]): slot `i < num_locals` is local `i`, stack
//! depth `d` is slot `num_locals + d`, scope depth `s` is slot
//! `num_locals + max_stack + s`, each an 8-bit tag and a 64-bit payload
//! (the value encoding of `es.sail`). The verifier fixes the stack height
//! before every instruction, so pushes and pops are writes of slots known
//! at lift time.
//!
//! The address of the instruction at byte `o` of a body is the body's base
//! address plus `o`. A branch's target is computed from it; a lookupswitch
//! runs its template and then the case template once per case-table entry.
//! A return writes its value to slot 0 and exits with [`Flow::Return`].
//! Operands of tags the model does not compute on leave through a guard
//! with [`TRAP_SLOW`] for the runtime primitive in [`Lifted::slow`]; a
//! domain-memory access out of bounds through one with [`TRAP_RANGE`].
//! Instructions that touch the object model are not in the model yet:
//! they decode, and [`lift`] refuses them with [`LiftError::NotYet`].

mod generated;
pub mod regs;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, RegFile, Width};

use crate::{DecodeError, Module, Verified};

pub(crate) use rt::St;
pub use rt::{TRAP_RANGE, TRAP_SLOW};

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

/// Why an instruction was not lifted.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No verified instruction has that index, or it does not decode.
    Decode(DecodeError),
    /// The instruction (by name) touches the object model, whose runtime
    /// primitives are not in the model yet.
    NotYet(&'static str),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::NotYet(name) => write!(f, "{name} has no semantics in the model yet"),
            LiftError::Unsupported(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

/// One lifted block.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes.
    pub len: u32,
    /// The runtime primitive of the slow path and the slots of its
    /// operands, when the instruction has one.
    pub slow: Option<(&'static str, Vec<u32>)>,
}

/// Lifts verified instruction `index` of body `body` of `module`, whose
/// code starts at address `base`.
///
/// # Errors
///
/// The instruction is not there or does not decode, its semantics are not
/// in the model yet, or the templates cannot express it.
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
    let frame = rt::Frame {
        pool: &module.abc().constant_pool,
        slots,
        sp: v.num_locals + ins.stack_in,
    };
    let pc = base.wrapping_add(u64::from(ins.offset));
    let mut b = Builder::new(regs::window(slots), Width::W64, pc);
    let mut st = St::new(code, at, Some(frame));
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
    let (next, flow) = st.finish(&mut b, pc, len).map_err(LiftError::Unsupported)?;
    let slow = st.slow.take();
    let block = b.finish(len, Exit { next, flow });
    Ok(Lifted { block, len, slow })
}
