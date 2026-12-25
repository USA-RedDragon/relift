//! Which template an instruction's bytes select: every opcode byte has
//! one, as the model's decode function has a clause for each.

use core::fmt;

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// There are no bytes.
    Short,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Short => f.write_str("the bytes end inside an instruction"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// The opcode byte of the instruction at the start of `bytes`. The
/// length comes from the template, which fetches the operand bytes it
/// needs.
///
/// # Errors
///
/// There are no bytes.
pub fn decode(bytes: &[u8]) -> Result<u8, DecodeError> {
    bytes.first().copied().ok_or(DecodeError::Short)
}
