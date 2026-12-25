//! Which template an instruction's bytes select: the opcode byte; an
//! opcode the model has no clause for has no template and fails to lift.

use core::fmt;

/// A template group. The discriminant is the group number of the
/// generated table (`cpus/mcs48/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// An opcode.
    Base = 0,
    /// The interrupt entries; no bytes select them.
    Accept = 1,
}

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

/// The group and opcode byte of the instruction at the start of `bytes`.
/// The length comes from the template, which fetches the operand bytes it
/// needs.
///
/// # Errors
///
/// There are no bytes.
pub fn decode(bytes: &[u8]) -> Result<(Group, u8), DecodeError> {
    bytes
        .first()
        .map(|b| (Group::Base, *b))
        .ok_or(DecodeError::Short)
}
