//! The structure of an IA-32 instruction as the templates see it: the
//! legacy prefixes, the opcode map and opcode, and the ModR/M byte, packed
//! into the template word; and the length of the ModR/M operand (SIB and
//! displacement). The immediate's length is the template's own
//! (`lift::generated`), so the whole length comes from the Sail model and
//! these rules.
//!
//! The prefix rules are the model's `scan_prefixes` outside 64-bit mode:
//! F2 and F3 cancel each other, the last segment override wins, and an
//! instruction is at most 15 bytes.

/// The opcode map.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Map {
    /// One-byte opcodes.
    Base = 0,
    /// `0F xx`.
    M0f = 1,
    /// `0F 38 xx`.
    M0f38 = 2,
    /// `0F 3A xx`.
    M0f3a = 3,
}

impl Map {
    /// The map of number `n` (0 to 3).
    pub fn from_index(n: u32) -> Map {
        match n & 3 {
            0 => Map::Base,
            1 => Map::M0f,
            2 => Map::M0f38,
            _ => Map::M0f3a,
        }
    }

    /// The escape bytes before the opcode.
    pub fn escape(self) -> &'static [u8] {
        match self {
            Map::Base => &[],
            Map::M0f => &[0x0F],
            Map::M0f38 => &[0x0F, 0x38],
            Map::M0f3a => &[0x0F, 0x3A],
        }
    }
}

/// The bits of the template word (64 bits; bits 63:32 are free for
/// prefix state the 32-bit layout has no room for).
pub mod word {
    /// The opcode byte, bits 7:0.
    pub const OPCODE: u64 = 0xFF;
    /// The byte after the opcode (the ModR/M byte when there is one),
    /// bits 15:8.
    pub const MODRM: u64 = 0xFF << 8;
    /// The shift of [`MODRM`].
    pub const MODRM_SHIFT: u32 = 8;
    /// The operand-size prefix 66.
    pub const OPSIZE: u64 = 1 << 16;
    /// The address-size prefix 67.
    pub const ADSIZE: u64 = 1 << 17;
    /// REP (F3).
    pub const REP: u64 = 1 << 18;
    /// REPNE (F2).
    pub const REPNE: u64 = 1 << 19;
    /// LOCK (F0).
    pub const LOCK: u64 = 1 << 20;
    /// The segment override, bits 23:21: 0 none, else 1 plus the model's
    /// segment number (ES CS SS DS FS GS).
    pub const SEG: u64 = 7 << 21;
    /// The shift of [`SEG`].
    pub const SEG_SHIFT: u32 = 21;
    /// The opcode map, bits 31:30.
    pub const MAP: u64 = 3 << 30;
    /// The shift of [`MAP`].
    pub const MAP_SHIFT: u32 = 30;
}

/// The longest instruction.
pub const MAX_LEN: usize = 15;

/// Why bytes do not start an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// The bytes end before the instruction does.
    Truncated,
    /// Longer than 15 bytes (#GP).
    TooLong,
}

/// The fixed part of an instruction: its prefixes, map and opcode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Head {
    /// The template word (the ModR/M field holds the byte after the opcode,
    /// or 0 past the end of the bytes).
    pub word: u64,
    /// The number of prefix bytes.
    pub prefixes: usize,
    /// The offset of the byte after the opcode.
    pub after_opcode: usize,
}

impl Head {
    /// The opcode map.
    pub fn map(&self) -> Map {
        Map::from_index(((self.word & word::MAP) >> word::MAP_SHIFT) as u32)
    }

    /// The opcode.
    pub fn opcode(&self) -> u8 {
        (self.word & word::OPCODE) as u8
    }

    /// The byte after the opcode.
    pub fn modrm(&self) -> u8 {
        ((self.word & word::MODRM) >> word::MODRM_SHIFT) as u8
    }

    /// Whether the address size is 16 bits (a 67 prefix).
    pub fn addr16(&self) -> bool {
        self.word & word::ADSIZE != 0
    }

    /// The segment override, as the model numbers segments.
    pub fn seg(&self) -> Option<u32> {
        match (self.word & word::SEG) >> word::SEG_SHIFT {
            0 => None,
            n => Some(n as u32 - 1),
        }
    }
}

/// Reads the prefixes, escape bytes and opcode at the start of `bytes`.
///
/// # Errors
///
/// The bytes end first, or there are more than 14 prefix bytes.
pub fn head(bytes: &[u8]) -> Result<Head, DecodeError> {
    let mut w = 0u64;
    let mut i = 0;
    loop {
        let b = *bytes.get(i).ok_or(DecodeError::Truncated)?;
        match b {
            0xF0 => w |= word::LOCK,
            0xF2 => w = (w & !word::REP) | word::REPNE,
            0xF3 => w = (w & !word::REPNE) | word::REP,
            0x26 | 0x2E | 0x36 | 0x3E | 0x64 | 0x65 => {
                let seg = match b {
                    0x26 => 0,
                    0x2E => 1,
                    0x36 => 2,
                    0x3E => 3,
                    0x64 => 4,
                    _ => 5,
                };
                w = (w & !word::SEG) | ((seg + 1) << word::SEG_SHIFT);
            }
            0x66 => w |= word::OPSIZE,
            0x67 => w |= word::ADSIZE,
            _ => break,
        }
        i += 1;
        if i >= MAX_LEN {
            return Err(DecodeError::TooLong);
        }
    }
    let prefixes = i;
    let at = |k: usize| bytes.get(k).copied().ok_or(DecodeError::Truncated);
    let map = if at(i)? != 0x0F {
        Map::Base
    } else {
        match at(i + 1)? {
            0x38 => Map::M0f38,
            0x3A => Map::M0f3a,
            _ => Map::M0f,
        }
    };
    let op_at = i + map.escape().len();
    let opcode = at(op_at)?;
    let next = bytes.get(op_at + 1).copied().unwrap_or(0);
    w |= u64::from(opcode)
        | (u64::from(next) << word::MODRM_SHIFT)
        | ((map as u64) << word::MAP_SHIFT);
    Ok(Head {
        word: w,
        prefixes,
        after_opcode: op_at + 1,
    })
}

/// The length of the bytes of a memory ModR/M operand after the ModR/M
/// byte (SIB and displacement), given the SIB byte when the ModR/M byte
/// calls for one; 0 for a register operand.
pub fn modrm_tail(modrm: u8, sib: u8, addr16: bool) -> usize {
    let md = modrm >> 6;
    let rm = modrm & 7;
    if md == 3 {
        return 0;
    }
    if addr16 {
        return match md {
            0 if rm == 6 => 2,
            0 => 0,
            1 => 1,
            _ => 2,
        };
    }
    let has_sib = rm == 4;
    let disp = match md {
        0 if rm == 5 => 4,
        0 if has_sib && sib & 7 == 5 => 4,
        0 => 0,
        1 => 1,
        _ => 4,
    };
    usize::from(has_sib) + disp
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prefixes_and_maps_pack_into_the_word() {
        let h = head(&[0x66, 0xF3, 0xF2, 0x65, 0x0F, 0x38, 0x00, 0xC1]).expect("decodes");
        assert_eq!(h.map(), Map::M0f38);
        assert_eq!(h.opcode(), 0x00);
        assert_eq!(h.modrm(), 0xC1);
        assert_eq!(h.prefixes, 4);
        assert_eq!(h.after_opcode, 7);
        assert_eq!(h.seg(), Some(5));
        assert_ne!(h.word & word::REPNE, 0);
        assert_eq!(h.word & word::REP, 0);
    }

    #[test]
    fn modrm_tails_follow_the_addressing_forms() {
        assert_eq!(modrm_tail(0x05, 0, false), 4);
        assert_eq!(modrm_tail(0x04, 0x25, false), 5);
        assert_eq!(modrm_tail(0x44, 0x24, false), 2);
        assert_eq!(modrm_tail(0x80, 0, false), 4);
        assert_eq!(modrm_tail(0xC0, 0, false), 0);
        assert_eq!(modrm_tail(0x06, 0, true), 2);
        assert_eq!(modrm_tail(0x40, 0, true), 1);
    }

    #[test]
    fn fifteen_prefixes_are_too_long() {
        assert_eq!(head(&[0x66; 16]), Err(DecodeError::TooLong));
    }
}
