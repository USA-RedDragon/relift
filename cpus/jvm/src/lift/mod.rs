//! Lifting JVM instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/jvm/sail/jvm.sail`).
//!
//! One instruction is one block over the register file of its method's
//! frame ([`regs::frame`](crate::regs::frame)), lifted at the operand stack
//! depth the stack pass found ([`crate::stack`]). The address of the
//! instruction at byte `i` of a method is the method's code address plus
//! `i`; branch targets are computed from it.
//!
//! A tableswitch or lookupswitch runs its template and then the case
//! template of its kind once per entry; the block's exit is the target of
//! the matching entry, or the default. A method return exits with
//! [`Flow::Return`]. Integer division by zero leaves through a guard with
//! [`TRAP_DIV_ZERO`], a field access through null with [`TRAP_NULL`];
//! `athrow` and a reference that does not link exit with a trap
//! [`TRAP_THROW`]. After a runtime call that can throw, the block tests
//! the pending exception (`rl_j_pending`, the read of `e->exc`) and leaves
//! for the address of the instruction with [`PENDING`] set, which the
//! frontend lifts as a throw; for an invoke whose setup can throw
//! (`rl_j_class_init`, `rl_j_vcall_target`, `rl_j_icall_target`) that
//! address is the call's target when an exception is pending. An invoke exits with [`Flow::Call`]; when the method
//! has a result, the return goes to the continuation (the address after
//! the invoke with [`CONT`] set), a second block that pushes `res` and goes
//! on. jsr, ret, jsr_w and invokedynamic decode but do not lift.

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, RegFile, Width};

use crate::pool::Resolver;
pub(crate) use rt::St;
pub use rt::{
    CONT, Call, Frame, PENDING, PRIMS, Prim, TRAP_DIV_ZERO, TRAP_NULL, TRAP_THROW, linkage, prim_of,
};

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// A template group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Group {
    /// An instruction, by its opcode.
    Base = 0,
    /// A wide instruction, by the opcode it modifies.
    Wide = 1,
    /// One entry of a tableswitch.
    Table = 2,
    /// One entry of a lookupswitch.
    Lookup = 3,
}

/// The opcode `wide`.
pub const WIDE: u8 = 0xc4;

/// The template of the instruction at byte `at` of `code`.
pub(crate) fn template_at(code: &[u8], at: usize) -> Result<GenFn, crate::DecodeError> {
    let op = *code.get(at).ok_or(crate::DecodeError::Empty)?;
    if op == WIDE {
        let m = *code.get(at + 1).ok_or(crate::DecodeError::Truncated)?;
        return generated::template(Group::Wide as u8, u16::from(m))
            .ok_or(crate::DecodeError::Undefined(op, Some(m)));
    }
    generated::template(Group::Base as u8, u16::from(op))
        .ok_or(crate::DecodeError::Undefined(op, None))
}

/// The template of a case group.
pub(crate) fn case_template(lookup: bool) -> Option<GenFn> {
    let g = if lookup { Group::Lookup } else { Group::Table };
    generated::template(g as u8, 0)
}

/// Whether the opcode `op` (in `group` [`Group::Base`] or [`Group::Wide`])
/// has a generated template.
pub fn has_template(group: Group, op: u8) -> bool {
    generated::template(group as u8, u16::from(op)).is_some()
}

/// Why an instruction was not lifted.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No instruction starts there.
    Decode(crate::DecodeError),
    /// An instruction a preverified CLDC class cannot hold (jsr, ret,
    /// jsr_w, invokedynamic), by name.
    Refused(&'static str),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Refused(n) => write!(f, "{n} is outside CLDC and is not lifted"),
            LiftError::Unsupported(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

/// One lifted instruction.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes.
    pub len: u32,
    /// The call it makes: where its arguments are.
    pub call: Option<Call>,
    /// The continuation of a call with a result, at the address after the
    /// invoke with [`CONT`] set.
    pub cont: Option<Block>,
}

/// Lifts the instruction at byte `at` of `code` (a method's code), at
/// address `pc`, over `frame` with `depth` operand slots in use, resolving
/// its references with `res`.
///
/// # Errors
///
/// No instruction starts there, CLDC excludes it, or the templates cannot
/// express it.
pub fn lift(
    code: &[u8],
    at: usize,
    pc: u64,
    frame: Frame,
    depth: u16,
    res: &dyn Resolver,
) -> Result<Lifted, LiftError> {
    let t = template_at(code, at).map_err(LiftError::Decode)?;
    let regs: RegFile = crate::regs::frame(frame.locals, frame.stack);
    let mut b = Builder::new(regs, Width::W64, pc);
    let mut st = St::lifter(code, at, pc, frame, depth, res);
    let word = u32::from(code[at]);
    let word = if word == u32::from(WIDE) {
        u32::from(code[at + 1])
    } else {
        word
    };
    if t(word, &mut b, &mut st).is_err() {
        return Err(LiftError::Unsupported("a template that refused"));
    }
    if st.refused() {
        return Err(LiftError::Refused(st.name.unwrap_or("?")));
    }
    if let Some(c) = st.switch() {
        let case = case_template(c.lookup)
            .ok_or(LiftError::Unsupported("a switch without case template"))?;
        for i in 0..c.n {
            if case(i as u32, &mut b, &mut st).is_err() {
                return Err(LiftError::Unsupported("a switch case"));
            }
        }
    }
    let after = st.depth();
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let block = b.finish(
        fin.len,
        Exit {
            next: fin.next,
            flow: fin.flow,
        },
    );
    let cont = match (fin.call, fin.flow) {
        (Some(c), Flow::Call { ret }) if c.ret > 0 => Some(continuation(
            frame,
            ret,
            after,
            c.ret,
            pc + u64::from(fin.len),
        )),
        _ => None,
    };
    Ok(Lifted {
        block,
        len: fin.len,
        call: fin.call,
        cont,
    })
}

/// The block at `addr` that pushes the `slots` result slots from `res` at
/// operand depth `depth` and jumps to `next`.
fn continuation(frame: Frame, addr: u64, depth: i32, slots: u16, next: u64) -> Block {
    let regs = crate::regs::frame(frame.locals, frame.stack);
    let mut b = Builder::new(regs, Width::W64, addr);
    let r = b.get(crate::regs::res(frame.locals, frame.stack));
    let base = u32::from(frame.locals) + depth.max(0) as u32;
    let lo = b.trunc(r, Width::W32);
    b.set(relift_ir::Reg(base as u16), lo);
    if slots == 2 {
        let hi = b.extract(r, 32, Width::W32);
        b.set(relift_ir::Reg(base as u16 + 1), hi);
    }
    b.finish(
        0,
        Exit {
            next: Next::Const(next),
            flow: Flow::Jump,
        },
    )
}
