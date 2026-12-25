//! The decode of one instruction, from the generated templates: the name,
//! the length and the operands the Sail model's decode reports, in the order
//! javap prints them, with the branch targets and, given a [`Pool`], the
//! instruction's operand stack effect.

use core::fmt;

use relift_ir::Builder;

use crate::lift::{self, WIDE};
use crate::pool::Pool;
use crate::regs;

/// An operand.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Operand {
    /// A local slot.
    Local(u16),
    /// A signed constant: bipush, sipush, the increment of iinc.
    Int(i32),
    /// A constant-pool index.
    Index(u16),
    /// A branch offset in bytes from the instruction (the default of a
    /// switch).
    Target(i32),
    /// A count: the argument slots of invokeinterface, the dimensions of
    /// multianewarray.
    Count(u8),
    /// The array type code of newarray (4 boolean to 11 long).
    Type(u8),
    /// A switch entry: its key and its offset from the switch.
    Case(i32, i32),
}

/// A decoded instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Insn {
    /// The opcode (0xc4 for a wide instruction).
    pub opcode: u8,
    /// The opcode a wide instruction modifies.
    pub wide: Option<u8>,
    /// The name, as javap prints it.
    pub name: &'static str,
    /// The length in bytes.
    pub len: u32,
    /// The operands.
    pub operands: Vec<Operand>,
    /// The branch offsets it may take.
    pub targets: Vec<i64>,
    /// Whether it may go on to the next instruction.
    pub falls: bool,
    /// The operand slots it pops at most and its net change of the depth;
    /// `None` without a pool, or when the pool did not type a reference.
    pub effect: Option<(u16, i32)>,
    /// Whether it refuses to lift (outside CLDC).
    pub refused: bool,
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// No byte at the position.
    Empty,
    /// An opcode the bytecode does not define, with the opcode a wide
    /// prefix modifies.
    Undefined(u8, Option<u8>),
    /// The instruction reads bytes past the end.
    Truncated,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Empty => f.write_str("no byte"),
            DecodeError::Undefined(o, None) => write!(f, "opcode {o:#04x} is no instruction"),
            DecodeError::Undefined(o, Some(m)) => {
                write!(f, "opcode {o:#04x} {m:#04x} is no instruction")
            }
            DecodeError::Truncated => f.write_str("the instruction runs past the code"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// Decodes the instruction at byte `at` of `code` (a method's code, so
/// that the switch padding is right); with `pool`, it also counts the
/// stack effect.
///
/// # Errors
///
/// No instruction starts there.
pub fn decode(code: &[u8], at: usize, pool: Option<&dyn Pool>) -> Result<Insn, DecodeError> {
    let t = lift::template_at(code, at)?;
    let op = code[at];
    let wide = (op == WIDE).then(|| code[at + 1]);
    let mut b = Builder::new(regs::frame(0, 0), relift_ir::Width::W64, 0);
    let mut st = lift::St::decoder(code, at, pool);
    let word = u32::from(wide.unwrap_or(op));
    t(word, &mut b, &mut st).map_err(|_| DecodeError::Undefined(op, wide))?;
    if st.bad().is_some() {
        return Err(DecodeError::Truncated);
    }
    if let Some(c) = st.switch() {
        let case = lift::case_template(c.lookup).ok_or(DecodeError::Undefined(op, None))?;
        for i in 0..c.n {
            case(i as u32, &mut b, &mut st).map_err(|_| DecodeError::Undefined(op, None))?;
        }
        if st.bad().is_some() {
            return Err(DecodeError::Truncated);
        }
    }
    let (targets, falls) = st.successors();
    Ok(Insn {
        opcode: op,
        wide,
        name: st.name.ok_or(DecodeError::Undefined(op, wide))?,
        len: st.len(),
        operands: std::mem::take(&mut st.ops),
        targets,
        falls,
        effect: st.effect(),
        refused: st.refused(),
    })
}
