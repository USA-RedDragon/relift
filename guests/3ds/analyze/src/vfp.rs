//! VFPv2 instructions as discovery sees them until the profile lifts them.
//!
//! The ARM11's VFP11 sits on coprocessors 10 and 11. Discovery needs only
//! what such an instruction does to the core: a transfer to a core
//! register (`VMOV Rt,Sn`, `VMOV Rt,Rt2,Dm`, `VMRS`) leaves it unknown, a
//! `VMRS APSR_nzcv` leaves the flags unknown, and a `VLDM`/`VSTM` with
//! writeback (`VPUSH`, `VPOP`) moves its base register; everything else
//! falls through with no core effect. [`stand_in`] gives a word with those
//! effects: a CP15 read for an unknown value (`MRC`, `MRRC`), an `ADD`/`SUB`
//! of the base, or `MOV r0,r0`.

const NOP: u32 = 0x01A0_0000;

/// Whether the ARM word `word` is a VFP instruction (coprocessor 10 or 11).
#[must_use]
pub fn is_vfp(word: u32, thumb: bool) -> bool {
    !thumb
        && word >> 28 != 0xF
        && (word >> 9) & 7 == 0b101
        && matches!((word >> 25) & 7, 0b110 | 0b111)
        && (word >> 24) & 0xF != 0xF
}

/// The stand-in for the VFP word `word` ([`is_vfp`]), keeping its
/// condition; `None` for any other word.
#[must_use]
pub fn stand_in(word: u32, thumb: bool) -> Option<u32> {
    if !is_vfp(word, thumb) {
        return None;
    }
    let cond = word & 0xF000_0000;
    let load = word & (1 << 20) != 0;
    let rt = (word >> 12) & 0xF;
    let rn = (word >> 16) & 0xF;
    if (word >> 24) & 0xF == 0b1110 {
        if word & 0x10 == 0 || !load {
            return Some(cond | NOP);
        }
        return Some(cond | 0x0E10_0F10 | rt << 12);
    }
    if (word >> 21) & 0x7F == 0b110_0010 {
        if !load {
            return Some(cond | NOP);
        }
        return Some(cond | 0x0C50_0F00 | rn << 16 | rt << 12);
    }
    let writeback = word & (1 << 21) != 0;
    if !writeback || rn == 15 {
        return Some(cond | NOP);
    }
    let up = word & (1 << 23) != 0;
    let op = if up { 0x0280_0000 } else { 0x0240_0000 };
    Some(cond | op | rn << 16 | rn << 12 | 0xF00 | (word & 0xFF))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn transfers_to_the_core_read_cp15_and_writeback_moves_the_base() {
        assert_eq!(stand_in(0xEEE1_1A10, false), Some(0xE1A0_0000));
        assert_eq!(stand_in(0xEEF1_FA10, false), Some(0xEE10_FF10));
        assert_eq!(stand_in(0xEE10_3A10, false), Some(0xEE10_3F10));
        assert_eq!(stand_in(0xEC51_0B10, false), Some(0xEC51_0F00));
        assert_eq!(stand_in(0xED2D_8B10, false), Some(0xE24D_DF10));
        assert_eq!(stand_in(0xECBD_8B10, false), Some(0xE28D_DF10));
        assert_eq!(stand_in(0xED9F_7B0B, false), Some(0xE1A0_0000));
        assert_eq!(stand_in(0x1E37_7A27, false), Some(0x11A0_0000));
        assert_eq!(stand_in(0xE591_0004, false), None);
        assert_eq!(stand_in(0xEE11_0F10, false), None);
        assert_eq!(stand_in(0xEEE1_1A10, true), None);
    }
}
