//! Which template an instruction's bytes select: the prefix bytes come
//! first (segment overrides, LOCK, REP and REPNE), then the opcode byte.

use core::fmt;

/// A template group. The discriminant is the group number of the generated
/// table (`cpus/x86/v30mz/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// A one-byte opcode after its prefixes.
    Base = 0,
    /// The interrupt entries; no bytes select them.
    Accept = 1,
    /// The native NEC V20/V30 `0F` page.
    Nec = 2,
}

/// Which 16-bit NEC instruction set and register file to lift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Profile {
    /// The WonderSwan CPU.
    V30mz,
    /// Native x86 mode of NEC V30; neither V20-specific quirks nor 8080 mode.
    V30,
}

impl Profile {
    /// Whether `byte` is a prefix in this profile.
    pub fn is_prefix(self, byte: u8) -> bool {
        is_prefix(byte) || self == Self::V30 && matches!(byte, 0x64 | 0x65)
    }
}

/// The most prefix bytes before an opcode.
pub const MAX_PREFIXES: usize = 9;

/// What the prefix bytes of an instruction leave for its opcode.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Prefix {
    /// The segment override, the last one given: 0 none, 1 ES, 2 CS, 3 SS,
    /// 4 DS.
    pub seg: u8,
    /// The repeat prefix, the last one given: 0 none, 1 REPNE (`F2`), 2 REP
    /// (`F3`), 3 REPNC (`64`) or 4 REPC (`65`) on V30.
    pub rep: u8,
    /// The number of repeat prefixes, which take clocks.
    pub reps: u8,
    /// The number of prefix bytes.
    pub len: u8,
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// The bytes end before the opcode byte.
    Short,
    /// More prefix bytes than the lifter takes.
    Prefixes,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Short => f.write_str("the bytes end inside an instruction"),
            DecodeError::Prefixes => f.write_str("too many prefix bytes"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// Whether `b` is a prefix byte.
pub fn is_prefix(b: u8) -> bool {
    matches!(b, 0x26 | 0x2E | 0x36 | 0x3E | 0xF0 | 0xF2 | 0xF3)
}

/// The prefixes and the opcode byte of the instruction at the start of
/// `bytes`.
///
/// # Errors
///
/// The bytes end before the opcode byte, or it has more than
/// [`MAX_PREFIXES`] prefixes.
pub fn decode(bytes: &[u8]) -> Result<(Prefix, u8), DecodeError> {
    decode_for(Profile::V30mz, bytes)
}

pub(crate) fn decode_for(profile: Profile, bytes: &[u8]) -> Result<(Prefix, u8), DecodeError> {
    let mut p = Prefix::default();
    for &b in bytes {
        if !profile.is_prefix(b) {
            return Ok((p, b));
        }
        if usize::from(p.len) == MAX_PREFIXES {
            return Err(DecodeError::Prefixes);
        }
        p.len += 1;
        match b {
            0x26 => p.seg = 1,
            0x2E => p.seg = 2,
            0x36 => p.seg = 3,
            0x3E => p.seg = 4,
            0xF2 => {
                p.rep = 1;
                p.reps += 1;
            }
            0x64 => {
                p.rep = 3;
                p.reps += 1;
            }
            0x65 => {
                p.rep = 4;
                p.reps += 1;
            }
            0xF3 => {
                p.rep = 2;
                p.reps += 1;
            }
            _ => {}
        }
    }
    Err(DecodeError::Short)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prefixes() {
        assert_eq!(decode(&[0x90]), Ok((Prefix::default(), 0x90)));
        let (p, op) = decode(&[0x26, 0xF3, 0x3E, 0xA4]).unwrap();
        assert_eq!(op, 0xA4);
        assert_eq!(
            p,
            Prefix {
                seg: 4,
                rep: 2,
                reps: 1,
                len: 3
            }
        );
        assert_eq!(decode(&[0xF0, 0xF2, 0xAE]).unwrap().0.rep, 1);
    }

    #[test]
    fn errors() {
        assert_eq!(decode(&[]), Err(DecodeError::Short));
        assert_eq!(decode(&[0x2E, 0x26]), Err(DecodeError::Short));
        assert_eq!(decode(&[0x2E; 12]), Err(DecodeError::Prefixes));
    }
}
