//! Which template an instruction's bytes select. A prefix byte (0x10,
//! 0x11) picks the page of the first prefix; any further prefix bytes are
//! skipped, one cycle each, and the opcode byte after them is looked up in
//! that page. An opcode the page has no template for runs as page 0 with
//! the prefixes dropped, as MAME's core does.

use core::fmt;

use crate::lift::has_template;

/// A template group. The discriminant is the group number of the
/// generated table (`cpus/m6809/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// An opcode of page 0.
    Base = 0,
    /// An opcode of page 2, after the prefix 0x10.
    Page2 = 1,
    /// An opcode of page 3, after the prefix 0x11.
    Page3 = 2,
    /// An interrupt entry.
    Accept = 3,
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// The bytes end before the opcode.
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

/// The group, the opcode byte and the number of bytes before the opcode
/// byte (the prefixes) of the instruction at the start of `bytes`. The
/// length comes from the template, which fetches the operand bytes it
/// needs.
///
/// # Errors
///
/// The bytes end before the opcode.
pub fn decode(bytes: &[u8]) -> Result<(Group, u8, u16), DecodeError> {
    let first = *bytes.first().ok_or(DecodeError::Short)?;
    if !matches!(first, 0x10 | 0x11) {
        return Ok((Group::Base, first, 0));
    }
    let n = bytes
        .iter()
        .take_while(|b| matches!(**b, 0x10 | 0x11))
        .count();
    let op = *bytes.get(n).ok_or(DecodeError::Short)?;
    let page = if first == 0x10 {
        Group::Page2
    } else {
        Group::Page3
    };
    let group = if has_template(page, op) {
        page
    } else {
        Group::Base
    };
    Ok((group, op, n as u16))
}
