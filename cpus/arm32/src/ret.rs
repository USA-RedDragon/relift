//! Which instructions return from a function: the ones the compilers
//! write for it. ARM has no return instruction, so the lifter does not
//! mark one (every return is a computed jump).

/// Whether `word` is an unconditional ARM return: `bx lr`, `mov pc, lr`,
/// `ldm sp!, {..., pc}` (`pop`) or `ldr pc, [sp], #4`. A hook that runs
/// before an instruction cannot treat a failed predicate as a return.
#[must_use]
pub fn is_return_arm(word: u32) -> bool {
    if word >> 28 != 0xe {
        return false;
    }
    let w = word & 0x0FFF_FFFF;
    w == 0x012F_FF1E
        || w == 0x01A0_F00E
        || w == 0x049D_F004
        || (w & 0x0FFF_0000 == 0x08BD_0000 && w & 0x8000 != 0)
}

/// Whether the Thumb instruction `half` is a return: `bx lr` or
/// `pop {..., pc}`.
#[must_use]
pub fn is_return_thumb(half: u32) -> bool {
    half == 0x4770 || half & 0xFFFF_FF00 == 0xBD00
}

/// Whether the instruction unit `word` of the given state is a return.
#[must_use]
pub fn is_return(word: u32, thumb: bool) -> bool {
    if thumb {
        is_return_thumb(word)
    } else {
        is_return_arm(word)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_usual_returns_are_returns() {
        assert!(is_return(0xE12F_FF1E, false));
        assert!(!is_return(0x112F_FF1E, false));
        assert!(is_return(0xE1A0_F00E, false));
        assert!(is_return(0xE8BD_8010, false));
        assert!(is_return(0xE49D_F004, false));
        assert!(is_return(0x4770, true));
        assert!(is_return(0xBD10, true));
    }

    #[test]
    fn other_jumps_are_not() {
        assert!(!is_return(0xE12F_FF13, false));
        assert!(!is_return(0xE8BD_0010, false));
        assert!(!is_return(0xE1A0_F003, false));
        assert!(!is_return(0x4718, true));
        assert!(!is_return(0xB510, true));
    }
}
