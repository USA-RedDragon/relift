//! The decode of one instruction, from the generated templates: the name,
//! the length and the operands the Sail model's decode reports, in the order
//! dexdump prints them.

use core::fmt;

use relift_ir::Builder;

use crate::lift::{self, Group};
use crate::regs;

/// An operand.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Operand {
    /// A register.
    Reg(u16),
    /// A literal, sign-extended to 64 bits.
    Lit(i64),
    /// A branch or payload offset in code units from the instruction.
    Target(i32),
    /// A constant-pool index: the kind (`string`, `type`, `field`,
    /// `method`, `proto`, `site`, `handle`, `vtable`, `offset`, `inline`)
    /// and the index.
    Index(&'static str, u32),
    /// A register range: the first register and the count.
    Range(u16, u16),
}

/// A decoded instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Insn {
    /// The opcode, the low byte of the first code unit.
    pub opcode: u8,
    /// The name, as dexdump prints it.
    pub name: &'static str,
    /// The length in code units.
    pub len: u32,
    /// The operands.
    pub operands: Vec<Operand>,
    /// Whether it is a payload (data, never executed).
    pub payload: bool,
}

/// Why code units are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// No code unit at the position.
    Empty,
    /// An opcode the bytecode does not define, with its first code unit.
    Undefined(u16),
    /// The instruction reads code units past the end.
    Truncated,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Empty => f.write_str("no code unit"),
            DecodeError::Undefined(w) => write!(f, "code unit {w:#06x} is no instruction"),
            DecodeError::Truncated => f.write_str("the instruction runs past the code"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// Decodes the instruction at code unit `at` of `code`.
///
/// # Errors
///
/// No instruction starts there.
pub fn decode(code: &[u16], at: usize) -> Result<Insn, DecodeError> {
    let w = *code.get(at).ok_or(DecodeError::Empty)?;
    let t = lift::template(Group::Base, w).ok_or(DecodeError::Undefined(w))?;
    let mut b = Builder::new(regs::frame(0), relift_ir::Width::W64, 0);
    let mut st = lift::St::new(code, at, 0, None);
    t(u32::from(w), &mut b, &mut st).map_err(|_| DecodeError::Undefined(w))?;
    if st.bad().is_some() {
        return Err(DecodeError::Truncated);
    }
    Ok(Insn {
        opcode: w as u8,
        name: st.name.ok_or(DecodeError::Undefined(w))?,
        len: st.len(),
        operands: std::mem::take(&mut st.ops),
        payload: st.is_payload(),
    })
}
