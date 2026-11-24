//! The CPUID feature bits a lifted program sees: one table, and a bit is
//! set only when every instruction form the feature stands for lifts. A
//! program (glibc's ifunc resolvers above all) that finds a bit set takes
//! the code paths of that feature, so a bit for forms the lifter refuses
//! would send it into a stop; when the forms land the bit turns on by
//! itself.

use crate::lift::lift_bytes;

/// One CPUID.1:EDX feature: its bit, its name, and encodings of the forms
/// that make it up (a sample that covers each class the feature adds).
pub struct Feature {
    /// The bit in CPUID leaf 1, register EDX.
    pub bit: u32,
    /// The feature's name in the manuals.
    pub name: &'static str,
    /// Encodings, each of one instruction, that must all lift.
    pub forms: &'static [&'static [u8]],
}

/// The features relift's x86 CPU layer knows how to report.
pub const FEATURES: &[Feature] = &[
    Feature {
        bit: 0,
        name: "FPU",
        forms: &[&[0xd9, 0xe8], &[0xdd, 0x00]],
    },
    Feature {
        bit: 4,
        name: "TSC",
        forms: &[&[0x0f, 0x31]],
    },
    Feature {
        bit: 8,
        name: "CX8",
        forms: &[&[0x0f, 0xc7, 0x08]],
    },
    Feature {
        bit: 15,
        name: "CMOV",
        forms: &[&[0x0f, 0x44, 0xc1]],
    },
    Feature {
        bit: 23,
        name: "MMX",
        forms: &[&[0x0f, 0x6f, 0xc1], &[0x0f, 0xef, 0xc1]],
    },
    Feature {
        bit: 24,
        name: "FXSR",
        forms: &[&[0x0f, 0xae, 0x00]],
    },
    Feature {
        bit: 25,
        name: "SSE",
        forms: &[&[0x0f, 0x58, 0xc1], &[0x0f, 0x28, 0xc1]],
    },
    Feature {
        bit: 26,
        name: "SSE2",
        forms: &[
            &[0x66, 0x0f, 0x6e, 0xd9],
            &[0x66, 0x0f, 0x7e, 0xd9],
            &[0x66, 0x0f, 0x6f, 0xc1],
            &[0x66, 0x0f, 0x70, 0xc1, 0x00],
            &[0x66, 0x0f, 0xd7, 0xc1],
            &[0x66, 0x0f, 0x74, 0xc1],
            &[0x66, 0x0f, 0xef, 0xc1],
            &[0x66, 0x0f, 0x58, 0xc1],
            &[0xf2, 0x0f, 0x10, 0xc1],
        ],
    },
];

/// Whether every form of `f` lifts.
pub fn lifts(f: &Feature) -> bool {
    f.forms.iter().all(|b| lift_bytes(b, 0x1000).is_ok())
}

/// CPUID.1:EDX: the bits of the features whose forms all lift.
pub fn edx() -> u32 {
    FEATURES
        .iter()
        .filter(|f| lifts(f))
        .fold(0, |m, f| m | 1 << f.bit)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_bit_is_set_exactly_when_all_its_forms_lift() {
        let edx = edx();
        for f in FEATURES {
            assert_eq!(edx >> f.bit & 1 == 1, lifts(f), "{}", f.name);
        }
    }

    #[test]
    fn the_integer_baseline_is_always_advertised() {
        let edx = edx();
        for name in ["FPU", "TSC", "CX8", "CMOV"] {
            let f = FEATURES.iter().find(|f| f.name == name).expect("known");
            assert!(lifts(f), "{name} forms must lift");
            assert_eq!(edx >> f.bit & 1, 1, "{name}");
        }
    }

    #[test]
    fn the_bits_are_distinct() {
        let mut seen = 0u32;
        for f in FEATURES {
            assert_eq!(seen >> f.bit & 1, 0, "{}", f.name);
            seen |= 1 << f.bit;
        }
    }
}
