//! Lifting Dalvik instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/dalvik/sail/dalvik.sail`).
//!
//! One instruction is one block over the register file of its method's
//! frame ([`regs::frame`](crate::regs::frame)). The address of the
//! instruction at code unit `i` of a method is the method's code address
//! plus `2 * i`; branch targets are computed from it.
//!
//! A packed-switch or sparse-switch runs its template and then the case
//! template of its kind once per payload entry; the block's exit is the
//! target of the matching entry, or the next instruction. A method return
//! exits with [`Flow::Return`] (next 0: the caller is the frame's). Integer
//! division by zero leaves through a guard with [`TRAP_DIV_ZERO`]; `throw`
//! exits with a trap [`TRAP_THROW`] after calling `rl_j_throw`. Payloads
//! are data and do not lift.

mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, RegFile, Width};

pub(crate) use rt::St;
pub use rt::{TRAP_DIV_ZERO, TRAP_THROW};

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// A template group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Group {
    /// An instruction, by its opcode (by its whole first code unit for the
    /// opcodes of [`whole_unit`]).
    Base = 0,
    /// One entry of a packed-switch payload.
    Packed = 1,
    /// One entry of a sparse-switch payload.
    Sparse = 2,
}

/// Whether the opcode `op` has its template keyed by the whole first code
/// unit: nop and the payloads (opcode 0x00, told apart by the high byte),
/// and return-void, goto/16 and goto/32, whose high byte must be zero.
pub fn whole_unit(op: u8) -> bool {
    matches!(op, 0x00 | 0x0e | 0x29 | 0x2a)
}

/// The template of the instruction whose first code unit is `w`, or of a
/// case group.
pub(crate) fn template(g: Group, w: u16) -> Option<GenFn> {
    let key = match g {
        Group::Base if whole_unit(w as u8) => w,
        Group::Base => w & 0xFF,
        _ => 0,
    };
    generated::template(g as u8, key)
}

/// Whether the opcode `op` has a generated template.
pub fn has_template(op: u8) -> bool {
    template(Group::Base, u16::from(op)).is_some()
}

/// Why an instruction was not lifted.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No instruction starts there.
    Decode(crate::DecodeError),
    /// Payload data, which never runs.
    Payload,
    /// A combination the templates cannot express.
    Unsupported(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Payload => f.write_str("payload data is not an instruction"),
            LiftError::Unsupported(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

/// One lifted block.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in code units.
    pub len: u32,
}

/// Lifts the instruction at code unit `at` of `code` (a method's code), at
/// address `pc`, over the frame of `registers` registers.
///
/// # Errors
///
/// No instruction starts there, it is a payload, or the templates cannot
/// express it.
pub fn lift(code: &[u16], at: usize, pc: u64, registers: u16) -> Result<Lifted, LiftError> {
    let w = *code
        .get(at)
        .ok_or(LiftError::Decode(crate::DecodeError::Empty))?;
    let undefined = LiftError::Decode(crate::DecodeError::Undefined(w));
    let t = template(Group::Base, w).ok_or(undefined.clone())?;
    let regs: RegFile = crate::regs::frame(registers);
    let mut b = Builder::new(regs, Width::W64, pc);
    let mut st = St::new(code, at, pc, Some((registers, crate::regs::res(registers))));
    t(u32::from(w), &mut b, &mut st).map_err(|_| undefined.clone())?;
    if st.is_payload() {
        return Err(LiftError::Payload);
    }
    if let Some(c) = st.switch() {
        let g = if c.sparse {
            Group::Sparse
        } else {
            Group::Packed
        };
        let case =
            template(g, 0).ok_or(LiftError::Unsupported("a switch without case template"))?;
        st.enter_case(c);
        for i in 0..c.size {
            case(u32::from(i), &mut b, &mut st).map_err(|_| undefined.clone())?;
        }
    }
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let block = b.finish(
        fin.len,
        Exit {
            next: fin.next,
            flow: fin.flow,
        },
    );
    debug_assert!(matches!(
        block.exit.flow,
        Flow::Jump | Flow::Return | Flow::Trap(_)
    ));
    Ok(Lifted {
        block,
        len: fin.len,
    })
}
