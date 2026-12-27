//! One immutable unswizzled V# shared by scalar and vector reads.
//! The draw reconstructs the bounded window from unmodified user data.

use super::{Inst, LowerError, Res, unsupported};

/// One-based USER_DATA indices and shifts for a 48-bit base and u32 byte count.
#[derive(Clone, Copy, Debug, Default, Eq, Ord, PartialEq, PartialOrd)]
pub struct RawWindow {
    pub pair: u32,
    pub base_lshift: u32,
    pub size_word: u32,
    pub size_rshift: u32,
    pub size_lshift: u32,
}

/// The descriptor occupies s0..3. The merged wave prologue has consumed
/// s3 by the time the first vector lane executes. No later stage reads it.
pub(super) fn descriptor(p: &[Inst], users: u32) -> Res<RawWindow> {
    let [base, right, left, mask, stride, control, ..] = p else {
        return Err(LowerError::Unsupported(
            "NGG incomplete raw descriptor".into(),
        ));
    };
    let pair = base.raw[0] & 255;
    let size = right.raw[0] & 255;
    let shift = |i: &Inst| (i.raw[0] >> 8) & 31;
    if base.raw[0] & 0xffffe000 != 0x8f808000
        || !(8..8 + users).contains(&pair)
        || !pair.is_multiple_of(2)
        || pair + 1 >= 8 + users
        || shift(base) < 2
        || shift(base) > 16
    {
        return unsupported(base, "NGG raw base must be a shifted user pair");
    }
    if right.raw[0] & 0xffffe000 != 0x90028000
        || !(8..8 + users).contains(&size)
        || left.raw[0] & 0xffffe0ff != 0x8f028002
        || shift(left) < 2
        || shift(left) > shift(right)
    {
        return unsupported(right, "NGG raw length must be a bounded user field");
    }
    if mask.raw[..2] != [0x8701ff01, 65535]
        || stride.raw[..2] != [0x8801ff01, 65536]
        || control.raw[..2] != [0xbe8303ff, 0x30000000]
    {
        return unsupported(control, "NGG raw V# stride, flags or bounds policy");
    }
    Ok(RawWindow {
        pair: pair - 7,
        base_lshift: shift(base),
        size_word: size - 7,
        size_rshift: shift(right),
        size_lshift: shift(left),
    })
}

#[derive(Default)]
pub(super) struct Reads {
    pub window: Option<RawWindow>,
    scalar: Option<u32>,
    uniform: [bool; 2],
    pending: bool,
    vector: bool,
}

impl Reads {
    fn known(&self, reg: u32) -> bool {
        matches!(reg, 106 | 107) && self.uniform[(reg - 106) as usize]
    }
    pub fn ready(&self) -> bool {
        self.vector && !self.pending
    }
    pub fn consume(&mut self, i: &Inst, defined: &mut [bool; 256]) -> Res<bool> {
        let word = i.raw[0];
        match i.name() {
            "S_BUFFER_LOAD_DWORD"
                if word & !0x1fc0 == 0xf4200000 && i.raw[1] & 0xfff00003 == 0xfa000000 =>
            {
                let dst = (word >> 6) & 127;
                if !(4..=107).contains(&dst) || self.scalar.is_some() {
                    return unsupported(i, "NGG scalar load destination");
                }
                self.scalar = Some(dst);
                if dst >= 106 {
                    self.uniform[(dst - 106) as usize] = true;
                }
                self.pending = true;
            }
            "BUFFER_LOAD_DWORDX2" | "BUFFER_LOAD_DWORDX3" | "BUFFER_LOAD_DWORDX4"
                if word & 0xfc03ffff == 0xe0001000 && i.raw[1] >> 16 == 0x8000 =>
            {
                let src = (i.raw[1] & 255) as usize;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                let count = match i.name() {
                    "BUFFER_LOAD_DWORDX2" => 2,
                    "BUFFER_LOAD_DWORDX3" => 3,
                    _ => 4,
                };
                if !defined[src]
                    || dst + count > 256
                    || (dst..dst + count).contains(&8)
                    || self.vector
                {
                    return unsupported(i, "NGG vector address or destination");
                }
                defined[dst..dst + count].fill(true);
                self.pending = true;
                self.vector = true;
            }
            "S_WAITCNT" if word == 0xbf8c0070 || (word == 0xbf8cc07f && !self.vector) => {
                self.pending = false
            }
            "S_AND_B32" | "S_LSHR_B32"
                if !self.pending
                    && self.known(word & 255)
                    && (128..=192).contains(&(word >> 8 & 255))
                    && matches!(word >> 16 & 127, 106 | 107) =>
            {
                self.uniform[((word >> 16 & 127) - 106) as usize] = true;
            }
            "V_MUL_LO_U32"
                if !self.pending
                    && word & 0xffffff00 == 0xd5690000
                    && i.raw[1] & 0xfffe0000 == 0x02020000
                    && self.known(i.raw[1] & 511)
                    && defined[(i.raw[1] >> 9 & 255) as usize]
                    && word & 255 != 8 =>
            {
                defined[(word & 255) as usize] = true;
            }
            "V_ADD_NC_U32"
                if !self.pending
                    && i.words() == 1
                    && self.known(word & 511)
                    && defined[(word >> 9 & 255) as usize]
                    && (word >> 17 & 255) != 8 =>
            {
                defined[(word >> 17 & 255) as usize] = true;
            }
            "V_MOV_B32"
                if word & 0xfe01ff00 == 0x7e000200
                    && Some(word & 255) == self.scalar
                    && !self.pending
                    && (word >> 17 & 255) != 8 =>
            {
                defined[(word >> 17 & 255) as usize] = true;
            }
            _ if self.pending && (self.vector || !i.name().starts_with("V_")) => {
                return unsupported(i, "NGG missing memory wait");
            }
            _ => return Ok(false),
        }
        Ok(true)
    }
}
