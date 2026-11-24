//! The structure of an IA-32 instruction as the templates see it: the
//! legacy prefixes, the opcode map and opcode, and the ModR/M byte, packed
//! into the template word; and the length of the ModR/M operand (SIB and
//! displacement). The immediate's length is the template's own
//! (`lift::generated`), so the whole length comes from the Sail model and
//! these rules.
//!
//! The prefix rules are the model's `scan_prefixes`: F2 and F3 cancel each
//! other, the last segment override wins, and an instruction is at most 15
//! bytes. In 64-bit mode ([`Mode::Long`]) a REX prefix (40 to 4F) counts
//! only as the last prefix before the opcode (a legacy prefix after it
//! clears it), the CS, DS, ES and SS overrides are null prefixes, and the
//! address-size prefix selects 32-bit addressing.
//!
//! A VEX prefix (C4 or C5; outside 64-bit mode only when the next byte's
//! top two bits are set, else it is LES or LDS) gives the map (VEX.mmmmm,
//! or 0F for C5), the mandatory prefix (VEX.pp, packed as 66, F3 or F2),
//! VEX.L, VEX.W and whether VEX.vvvv names a register into the word, and in
//! 64-bit mode VEX.R, X and B as the REX bits, as the model's `decode_vex2`
//! and `decode_vex3` read them; vvvv itself is [`Head::vvvv`], a lift-time
//! value no template splits on.

/// The processor mode the code runs in.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Mode {
    /// 32-bit protected-mode user code (compatibility mode under a 64-bit
    /// kernel): CS.D = 1, flat segments but FS and GS.
    #[default]
    Protected,
    /// 64-bit mode: CS.L = 1, REX prefixes, 16 general-purpose registers,
    /// RIP-relative addressing.
    Long,
}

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
    /// The ModR/M.reg field, bits 13:11.
    pub const MODRM_REG: u64 = 7 << 11;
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
    /// A REX prefix (64-bit mode only), bit 32; its low four bits W R X B
    /// are bits 36:33.
    pub const REX: u64 = 1 << 32;
    /// REX.B, the high bit of the ModR/M r/m field, the SIB base or the
    /// opcode's register.
    pub const REX_B: u64 = 1 << 33;
    /// REX.X, the high bit of the SIB index.
    pub const REX_X: u64 = 1 << 34;
    /// REX.R, the high bit of the ModR/M reg field.
    pub const REX_R: u64 = 1 << 35;
    /// REX.W, a 64-bit operand size.
    pub const REX_W: u64 = 1 << 36;
    /// Every REX bit.
    pub const REX_ALL: u64 = 0x1F << 32;
    /// The segment override, bits 23:21: 0 none, else 1 plus the model's
    /// segment number (ES CS SS DS FS GS).
    pub const SEG: u64 = 7 << 21;
    /// The shift of [`SEG`].
    pub const SEG_SHIFT: u32 = 21;
    /// A VEX prefix: the map field is VEX's (0F, 0F 38 or 0F 3A) and the
    /// prefix bits are VEX.pp.
    pub const VEX: u64 = 1 << 24;
    /// VEX.L, 256-bit vectors.
    pub const VEX_L: u64 = 1 << 25;
    /// VEX.W.
    pub const VEX_W: u64 = 1 << 26;
    /// VEX.vvvv is not 1111b: it names a register (the model's
    /// `pfx.vex_vvvv != 0`).
    pub const VEX_V: u64 = 1 << 27;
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
    /// The mode it was decoded in.
    pub mode: Mode,
    /// VEX.vvvv as the model's `vex_vvvv` holds it (inverted: 0 is
    /// 1111b); 0 without a VEX prefix.
    pub vvvv: u8,
    /// The model raises #UD before any template runs: a VEX prefix after
    /// a LOCK, 66, F2, F3 or REX prefix (`vex_after_legacy_prefix`), or a
    /// VEX map other than 0F, 0F 38 and 0F 3A (`vex_check_form`).
    pub vex_ud: bool,
}

impl Head {
    /// The opcode map.
    pub fn map(&self) -> Map {
        Map::from_index(((self.word & word::MAP) >> word::MAP_SHIFT) as u32)
    }

    /// Whether the instruction has a VEX prefix.
    pub fn vex(&self) -> bool {
        self.word & word::VEX != 0
    }

    /// The template table's map number: the map, plus 4 with VEX.
    pub fn table(&self) -> u8 {
        self.map() as u8 | if self.vex() { 4 } else { 0 }
    }

    /// The opcode.
    pub fn opcode(&self) -> u8 {
        (self.word & word::OPCODE) as u8
    }

    /// The byte after the opcode.
    pub fn modrm(&self) -> u8 {
        ((self.word & word::MODRM) >> word::MODRM_SHIFT) as u8
    }

    /// Whether the address size is 16 bits (a 67 prefix outside 64-bit
    /// mode).
    pub fn addr16(&self) -> bool {
        self.mode == Mode::Protected && self.word & word::ADSIZE != 0
    }

    /// The address size in bits: 16, 32 or 64.
    pub fn addr_bits(&self) -> u32 {
        match (self.mode, self.word & word::ADSIZE != 0) {
            (Mode::Protected, false) | (Mode::Long, true) => 32,
            (Mode::Protected, true) => 16,
            (Mode::Long, false) => 64,
        }
    }

    /// Whether the word has `bit` (one of the REX bits) set.
    pub fn rex(&self, bit: u64) -> bool {
        self.word & bit != 0
    }

    /// The segment override, as the model numbers segments.
    pub fn seg(&self) -> Option<u32> {
        match (self.word & word::SEG) >> word::SEG_SHIFT {
            0 => None,
            n => Some(n as u32 - 1),
        }
    }
}

/// Reads the prefixes, escape bytes and opcode of 32-bit code at the start
/// of `bytes`.
///
/// # Errors
///
/// The bytes end first, or there are more than 14 prefix bytes.
pub fn head(bytes: &[u8]) -> Result<Head, DecodeError> {
    head_in(bytes, Mode::Protected)
}

/// Reads the prefixes, escape bytes and opcode at the start of `bytes` in
/// `mode`.
///
/// # Errors
///
/// The bytes end first, or there are more than 14 prefix bytes.
pub fn head_in(bytes: &[u8], mode: Mode) -> Result<Head, DecodeError> {
    let long = mode == Mode::Long;
    let mut w = 0u64;
    let mut i = 0;
    loop {
        let b = *bytes.get(i).ok_or(DecodeError::Truncated)?;
        if long && (0x40..=0x4F).contains(&b) {
            w = (w & !word::REX_ALL) | word::REX | (u64::from(b & 0xF) << 33);
            i += 1;
            if i >= MAX_LEN {
                return Err(DecodeError::TooLong);
            }
            continue;
        }
        if matches!(
            b,
            0xF0 | 0xF2 | 0xF3 | 0x26 | 0x2E | 0x36 | 0x3E | 0x64 | 0x65 | 0x66 | 0x67
        ) {
            w &= !word::REX_ALL;
        }
        match b {
            0x26 | 0x2E | 0x36 | 0x3E if long => {}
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
    if matches!(at(i)?, 0xC4 | 0xC5) && (long || at(i + 1)? >> 6 == 3) {
        return vex(bytes, w, prefixes, mode);
    }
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
        mode,
        vvvv: 0,
        vex_ud: false,
    })
}

/// The head of a VEX instruction whose C4 or C5 byte is at `at`, after
/// legacy prefixes `legacy` (their word bits), in `mode`.
fn vex(bytes: &[u8], legacy: u64, at: usize, mode: Mode) -> Result<Head, DecodeError> {
    let long = mode == Mode::Long;
    let get = |k: usize| bytes.get(k).copied().ok_or(DecodeError::Truncated);
    let c4 = get(at)? == 0xC4;
    let b1 = get(at + 1)?;
    let (map, payload, op_at) = if c4 {
        (b1 & 0x1F, get(at + 2)?, at + 3)
    } else {
        (1, b1, at + 2)
    };
    if op_at >= MAX_LEN {
        return Err(DecodeError::TooLong);
    }
    let opcode = get(op_at)?;
    let next = bytes.get(op_at + 1).copied().unwrap_or(0);
    let vvvv = 15 - ((payload >> 3) & 15);
    let pp = match payload & 3 {
        1 => word::OPSIZE,
        2 => word::REP,
        3 => word::REPNE,
        _ => 0,
    };
    let mut w = (legacy & (word::SEG | word::ADSIZE))
        | word::VEX
        | pp
        | u64::from(opcode)
        | (u64::from(next) << word::MODRM_SHIFT);
    if (1..=3).contains(&map) {
        w |= u64::from(map) << word::MAP_SHIFT;
    }
    if payload & 4 != 0 {
        w |= word::VEX_L;
    }
    if c4 && payload & 0x80 != 0 {
        w |= word::VEX_W;
        if long {
            w |= word::REX_W;
        }
    }
    if vvvv != 0 {
        w |= word::VEX_V;
    }
    if long {
        w |= word::REX;
        if b1 & 0x80 == 0 {
            w |= word::REX_R;
        }
        if c4 && b1 & 0x40 == 0 {
            w |= word::REX_X;
        }
        if c4 && b1 & 0x20 == 0 {
            w |= word::REX_B;
        }
    }
    let bad = word::LOCK | word::OPSIZE | word::REP | word::REPNE | word::REX;
    Ok(Head {
        word: w,
        prefixes: at,
        after_opcode: op_at + 1,
        mode,
        vvvv,
        vex_ud: legacy & bad != 0 || !(1..=3).contains(&map),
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
    fn vex_prefixes_pack_into_the_word() {
        let h = head(&[0xC4, 0xE2, 0x75, 0x98, 0xC2]).expect("decodes");
        assert!(h.vex() && !h.vex_ud);
        assert_eq!((h.map(), h.opcode(), h.modrm()), (Map::M0f38, 0x98, 0xC2));
        assert_eq!(h.vvvv, 1);
        assert_eq!(h.after_opcode, 4);
        assert_ne!(h.word & word::VEX_L, 0);
        assert_ne!(h.word & word::OPSIZE, 0);
        assert_eq!(h.word & word::VEX_W, 0);
        let h = head(&[0xC5, 0xF8, 0x77]).expect("decodes");
        assert_eq!((h.map(), h.vvvv, h.after_opcode), (Map::M0f, 0, 3));
        assert_eq!(h.word & word::VEX_V, 0);
        assert!(head(&[0x66, 0xC5, 0xF8, 0x77]).expect("decodes").vex_ud);
        assert!(!head(&[0xC5, 0x06]).expect("decodes").vex());
        let h = head_in(&[0xC4, 0x41, 0xF5, 0xFE, 0xC2], Mode::Long).expect("decodes");
        assert!(h.vex() && h.rex(word::REX_R) && !h.rex(word::REX_X) && h.rex(word::REX_B));
        assert!(h.rex(word::REX_W) && h.rex(word::VEX_W));
        assert!(
            head_in(&[0xC5, 0x06, 0x00], Mode::Long)
                .expect("decodes")
                .vex()
        );
        assert!(
            head_in(&[0x48, 0xC5, 0xF8, 0x77], Mode::Long)
                .expect("decodes")
                .vex_ud
        );
    }

    #[test]
    fn rex_is_a_prefix_only_last_and_in_64_bit_mode() {
        let h = head_in(&[0x48, 0x01, 0xC8], Mode::Long).expect("decodes");
        assert_eq!(h.opcode(), 0x01);
        assert_eq!(h.prefixes, 1);
        assert!(h.rex(word::REX) && h.rex(word::REX_W) && !h.rex(word::REX_B));
        let h = head_in(&[0x41, 0x66, 0x01, 0xC8], Mode::Long).expect("decodes");
        assert_eq!(h.word & word::REX_ALL, 0);
        assert_ne!(h.word & word::OPSIZE, 0);
        let h = head_in(&[0x66, 0x45, 0x01, 0xC8], Mode::Long).expect("decodes");
        assert_eq!(
            h.word & word::REX_ALL,
            word::REX | word::REX_R | word::REX_B
        );
        let h = head_in(&[0x2E, 0x64, 0x3E, 0x8B, 0x00], Mode::Long).expect("decodes");
        assert_eq!(h.seg(), Some(4));
        let h = head(&[0x48, 0x01, 0xC8]).expect("decodes");
        assert_eq!(h.opcode(), 0x48);
        assert_eq!(h.prefixes, 0);
        let h = head_in(&[0x67, 0x8B, 0x00], Mode::Long).expect("decodes");
        assert!(!h.addr16());
        assert_eq!(h.addr_bits(), 32);
    }

    #[test]
    fn fifteen_prefixes_are_too_long() {
        assert_eq!(head(&[0x66; 16]), Err(DecodeError::TooLong));
    }
}
