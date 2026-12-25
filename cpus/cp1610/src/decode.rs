//! Which template an instruction's words select: the low ten bits of the
//! first word pick a decle's template, except the jumps (decle 0x004),
//! whose template the second word's bits 9, 8, 1 and 0 pick, and the
//! external reference reads after SDBD, which have templates of their own.

use core::fmt;

/// A template group. The discriminant is the group number of the
/// generated table (`cpus/cp1610/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// A decle.
    Base = 0,
    /// A decle 0x280 to 0x3FF after SDBD.
    Double = 1,
    /// A jump, by its second word.
    Jump = 2,
    /// The interrupt and reset entries; no words select them.
    Accept = 3,
}

/// Why words are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// The words end inside an instruction.
    Short,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Short => f.write_str("the words end inside an instruction"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// The decle in a word: its low ten bits.
pub fn decle(w: u16) -> u16 {
    w & 0x3FF
}

/// The group and code of the instruction at the start of `words`, after
/// SDBD when `double`. The length comes from the template.
///
/// # Errors
///
/// The words end inside the part of the instruction the choice needs.
pub fn decode(words: &[u16], double: bool) -> Result<(Group, u16), DecodeError> {
    let op = decle(*words.first().ok_or(DecodeError::Short)?);
    if op == 0x004 {
        let w = *words.get(1).ok_or(DecodeError::Short)?;
        return Ok((Group::Jump, ((w >> 6) & 0xC) | (w & 3)));
    }
    if double && op >= 0x280 {
        return Ok((Group::Double, op));
    }
    Ok((Group::Base, op))
}
