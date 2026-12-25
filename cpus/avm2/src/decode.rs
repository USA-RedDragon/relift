//! The decode of one instruction, from the generated templates: the name,
//! the length and the operands the Sail model's decode reports.

use core::fmt;

use crate::lift::{self, Group};

/// An operand.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Operand {
    /// A u30 or u8 immediate: what it is (`multiname`, `string`, `int`,
    /// `uint`, `double`, `namespace`, `method`, `class`, `exception`,
    /// `disp`, `count`, `local`, `slot`, `scope`, `line`, `flag`,
    /// `register`, `extra`, `byte`, `short`) and its value (`short` is
    /// sign-extended from 16 bits).
    Arg(&'static str, u32),
    /// A branch offset in bytes from the end of the instruction.
    Offset(i32),
}

/// A decoded instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Insn {
    /// The opcode byte.
    pub opcode: u8,
    /// The name, as the AVM2 Overview spells it.
    pub name: &'static str,
    /// The length in bytes.
    pub len: u32,
    /// The operands, in the order of the encoding; a lookupswitch's are its
    /// default offset, its case count and its count + 1 case offsets.
    pub operands: Vec<Operand>,
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// No byte at the position.
    Empty,
    /// An opcode the bytecode does not define.
    Undefined(u8),
    /// The instruction runs past the end of the code.
    Truncated,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Empty => f.write_str("no byte"),
            DecodeError::Undefined(b) => write!(f, "opcode {b:#04x} is no instruction"),
            DecodeError::Truncated => f.write_str("the instruction runs past the code"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// Decodes the instruction at byte `at` of `code`.
///
/// # Errors
///
/// No instruction starts there, or it runs past the end of `code`.
pub fn decode(code: &[u8], at: usize) -> Result<Insn, DecodeError> {
    let op = *code.get(at).ok_or(DecodeError::Empty)?;
    let t = lift::template(Group::Base, op).ok_or(DecodeError::Undefined(op))?;
    let mut b = lift::builder();
    let mut st = lift::St::new(code, at, None);
    lift::run(t, u32::from(op), &mut b, &mut st);
    let rest = (code.len() - at) as i128;
    let len = st.len.ok_or(DecodeError::Undefined(op))?;
    if len > rest {
        return Err(DecodeError::Truncated);
    }
    if let Some((count, base)) = st.cases {
        let case = lift::template(Group::Case, 0).ok_or(DecodeError::Undefined(op))?;
        st.enter_cases(base);
        for i in 0..=count {
            lift::run(case, i as u32, &mut b, &mut st);
        }
    }
    Ok(Insn {
        opcode: op,
        name: st.name.ok_or(DecodeError::Undefined(op))?,
        len: len as u32,
        operands: st.ops,
    })
}
