//! A Thumb instruction is the low halfword of the word the lifter is given:
//! the upper 16 bits change nothing, on every profile and every halfword.

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32::lift::{self, LiftError};

const PC: u32 = 0x0010_0100;

fn lifted(word: u32, profile: Profile) -> String {
    match lift::lift_for(word, PC, true, profile) {
        Ok(l) => format!("{:?} {:?} {:?}", l.enc, l.block, l.bus),
        Err(LiftError::Unallocated(w)) => format!("unallocated {:#06x}", w & 0xffff),
        Err(e) => format!("{e:?}"),
    }
}

#[test]
fn a_thumb_halfword_lifts_the_same_whatever_its_upper_bits() {
    for profile in [Profile::V4t, Profile::V5te, Profile::V6k] {
        for h in 0..=0xffff_u32 {
            let want = lifted(h, profile);
            for upper in [0x8000_u32, 0xffff, 0x5a5a] {
                let word = upper << 16 | h;
                assert_eq!(
                    lifted(word, profile),
                    want,
                    "{profile:?} halfword {h:#06x} with {word:#010x}"
                );
            }
        }
    }
}
