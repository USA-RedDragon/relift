//! Which template an instruction's bytes select: the page the first byte
//! names (0xCE and 0xCF are prefixes) and the opcode byte.

use core::fmt;

/// A template group. The discriminant is the group number of the
/// generated table (`cpus/s1c88/gen`) and the model's `Page`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// No prefix: the first byte is the opcode.
    Base = 0,
    /// The page of prefix 0xCE.
    Ce = 1,
    /// The page of prefix 0xCF.
    Cf = 2,
    /// The exception entries; no bytes select them.
    Accept = 3,
}

impl Group {
    /// The groups bytes select, in the order of their numbers.
    pub const PAGES: [Group; 3] = [Group::Base, Group::Ce, Group::Cf];
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// The bytes end before the opcode byte.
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

/// The page of the first byte `b`.
pub fn page(b: u8) -> Group {
    match b {
        0xCE => Group::Ce,
        0xCF => Group::Cf,
        _ => Group::Base,
    }
}

/// The group and opcode byte of the instruction at the start of `bytes`.
///
/// # Errors
///
/// The bytes end before the opcode byte.
pub fn decode(bytes: &[u8]) -> Result<(Group, u8), DecodeError> {
    let b0 = *bytes.first().ok_or(DecodeError::Short)?;
    Ok(match page(b0) {
        Group::Base => (Group::Base, b0),
        g => (g, *bytes.get(1).ok_or(DecodeError::Short)?),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pages() {
        assert_eq!(decode(&[0x40]), Ok((Group::Base, 0x40)));
        assert_eq!(decode(&[0xCE, 0xD9]), Ok((Group::Ce, 0xD9)));
        assert_eq!(decode(&[0xCF, 0x6E, 0, 0]), Ok((Group::Cf, 0x6E)));
        assert_eq!(decode(&[]), Err(DecodeError::Short));
        assert_eq!(decode(&[0xCE]), Err(DecodeError::Short));
    }
}
