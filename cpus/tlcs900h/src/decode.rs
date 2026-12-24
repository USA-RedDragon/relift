//! Which template an instruction's bytes select: the page the first byte
//! names (with the operand size of the prefixed pages) and the opcode byte,
//! which on the prefixed pages follows the addressing-mode bytes.

use core::fmt;

/// A template group. The discriminant is the group number of the
/// generated table (`cpus/tlcs900h/gen`) and the model's `Page`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// No prefix: the first byte is the opcode.
    Base = 0,
    /// A byte at a memory operand (prefixes 0x80-0x8F, 0xC0-0xC5).
    SrcB = 1,
    /// A word at a memory operand (0x90-0x9F, 0xD0-0xD5).
    SrcW = 2,
    /// A long at a memory operand (0xA0-0xAF, 0xE0-0xE5).
    SrcL = 3,
    /// A byte register (0xC7-0xCF).
    RegB = 4,
    /// A word register (0xD7-0xDF).
    RegW = 5,
    /// A long register (0xE7-0xEF).
    RegL = 6,
    /// A memory operand as a destination or an address (0xB0-0xBF,
    /// 0xF0-0xF5).
    Dst = 7,
    /// The interrupt entries; no bytes select them.
    Accept = 8,
    /// The addressing mode of a memory page, by its first byte: a template
    /// run before the opcode's own.
    Mode = 9,
}

impl Group {
    /// Whether the group's operand is in memory, at the address the mode
    /// template of the first byte gives.
    pub fn memory(self) -> bool {
        matches!(self, Group::SrcB | Group::SrcW | Group::SrcL | Group::Dst)
    }

    /// The groups bytes select, in the order of their numbers.
    pub const PAGES: [Group; 8] = [
        Group::Base,
        Group::SrcB,
        Group::SrcW,
        Group::SrcL,
        Group::RegB,
        Group::RegW,
        Group::RegL,
        Group::Dst,
    ];
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// The bytes end before the opcode byte.
    Short,
    /// A first byte or addressing-mode byte the CPU does not define.
    Invalid,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Short => f.write_str("the bytes end inside an instruction"),
            DecodeError::Invalid => f.write_str("an undefined prefix or addressing mode"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// The page of the first byte `b`.
pub fn page(b: u8) -> Group {
    match b {
        0x80..=0x8F => Group::SrcB,
        0x90..=0x9F => Group::SrcW,
        0xA0..=0xAF => Group::SrcL,
        0xB0..=0xBF | 0xF0..=0xF6 => Group::Dst,
        0xC0..=0xC6 => Group::SrcB,
        0xD0..=0xD6 => Group::SrcW,
        0xE0..=0xE6 => Group::SrcL,
        0xC7..=0xCF => Group::RegB,
        0xD7..=0xDF => Group::RegW,
        0xE7..=0xEF => Group::RegL,
        _ => Group::Base,
    }
}

/// The number of addressing-mode bytes after the first byte of a prefixed
/// instruction.
fn mode_len(bytes: &[u8]) -> Result<usize, DecodeError> {
    let at = |i: usize| bytes.get(i).copied().ok_or(DecodeError::Short);
    let b0 = at(0)?;
    Ok(match b0 {
        0x80..=0xBF => usize::from(b0 & 8 != 0),
        _ => match b0 & 0x0F {
            0 | 4 | 5 | 7 => 1,
            1 => 2,
            2 => 3,
            3 => match at(1)? {
                c if c & 3 == 0 => 1,
                c if c & 3 == 1 => 3,
                0x03 | 0x07 => 3,
                0x13 if b0 == 0xF3 => 3,
                _ => return Err(DecodeError::Invalid),
            },
            8..=0xF => 0,
            _ => return Err(DecodeError::Invalid),
        },
    })
}

/// The group, opcode byte and the opcode byte's offset of the instruction
/// at the start of `bytes`.
///
/// # Errors
///
/// The bytes end before the opcode byte, or the prefix or its addressing
/// mode is undefined.
pub fn decode(bytes: &[u8]) -> Result<(Group, u8, usize), DecodeError> {
    let b0 = bytes.first().copied().ok_or(DecodeError::Short)?;
    let group = page(b0);
    if group == Group::Base {
        return Ok((group, b0, 0));
    }
    let off = 1 + mode_len(bytes)?;
    let code = bytes.get(off).copied().ok_or(DecodeError::Short)?;
    Ok((group, code, off))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pages() {
        assert_eq!(decode(&[0x00]), Ok((Group::Base, 0x00, 0)));
        assert_eq!(decode(&[0xF8]), Ok((Group::Base, 0xF8, 0)));
        assert_eq!(
            decode(&[0xF7, 0, 0x10, 0, 5, 0]),
            Ok((Group::Base, 0xF7, 0))
        );
        assert_eq!(decode(&[0x81, 0x21]), Ok((Group::SrcB, 0x21, 1)));
        assert_eq!(decode(&[0x99, 0x10, 0x21]), Ok((Group::SrcW, 0x21, 2)));
        assert_eq!(decode(&[0xE2, 1, 2, 3, 0x20]), Ok((Group::SrcL, 0x20, 4)));
        assert_eq!(
            decode(&[0xC3, 0xE1, 0x10, 0, 0x20]),
            Ok((Group::SrcB, 0x20, 4))
        );
        assert_eq!(
            decode(&[0xD3, 0x03, 0xF0, 0xE0, 0x20]),
            Ok((Group::SrcW, 0x20, 4))
        );
        assert_eq!(decode(&[0xC9, 0xC8, 5]), Ok((Group::RegB, 0xC8, 1)));
        assert_eq!(decode(&[0xE7, 0x14, 0x88]), Ok((Group::RegL, 0x88, 2)));
        assert_eq!(decode(&[0xB2, 0x40]), Ok((Group::Dst, 0x40, 1)));
        assert_eq!(decode(&[0xF3, 0x13, 4, 0, 0x30]), Ok((Group::Dst, 0x30, 4)));
        assert_eq!(decode(&[0xF5, 0xF4, 0x40]), Ok((Group::Dst, 0x40, 2)));
    }

    #[test]
    fn invalid() {
        assert_eq!(decode(&[0xC6, 0]), Err(DecodeError::Invalid));
        assert_eq!(decode(&[0xC3, 0x13, 0, 0, 0]), Err(DecodeError::Invalid));
        assert_eq!(decode(&[0xF6, 0]), Err(DecodeError::Invalid));
    }

    #[test]
    fn short() {
        assert_eq!(decode(&[]), Err(DecodeError::Short));
        assert_eq!(decode(&[0x80]), Err(DecodeError::Short));
        assert_eq!(decode(&[0xC3, 0x01, 0]), Err(DecodeError::Short));
    }
}
