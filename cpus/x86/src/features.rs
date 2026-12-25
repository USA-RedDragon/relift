//! The CPUID feature bits a lifted program sees: one table, and a bit is
//! set only when every instruction form the feature stands for lifts. A
//! program (glibc's ifunc resolvers above all) that finds a bit set takes
//! the code paths of that feature, so a bit for forms the lifter refuses
//! would send it into a stop; when the forms land the bit turns on by
//! itself.

use crate::lift::{LiftError, lift_bytes};

/// One CPUID.1 feature: its bit, its name, and encodings of the forms that
/// make it up (a sample that covers each class the feature adds).
pub struct Feature {
    /// The bit in CPUID leaf 1, register EDX ([`FEATURES`]) or ECX
    /// ([`FEATURES_ECX`]).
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
        forms: &[
            &[0x0f, 0x58, 0xc1],
            &[0x0f, 0x28, 0xc1],
            &[0x0f, 0xae, 0xf8],
        ],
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
            &[0x0f, 0xae, 0xf0],
            &[0x0f, 0xae, 0xe8],
        ],
    },
];

/// The CPUID.1:ECX features relift's x86 CPU layer knows how to report.
pub const FEATURES_ECX: &[Feature] = &[
    Feature {
        bit: 0,
        name: "SSE3",
        forms: &[
            &[0xf2, 0x0f, 0x7c, 0xc1],
            &[0x66, 0x0f, 0x7d, 0xc1],
            &[0xf2, 0x0f, 0xd0, 0xc1],
            &[0xf2, 0x0f, 0xf0, 0x01],
            &[0xf3, 0x0f, 0x12, 0xc1],
            &[0xf3, 0x0f, 0x16, 0xc1],
            &[0xf2, 0x0f, 0x12, 0xc1],
            &[0xdb, 0x08],
            &[0xdd, 0x08],
            &[0xdf, 0x08],
        ],
    },
    Feature {
        bit: 9,
        name: "SSSE3",
        forms: &[
            &[0x66, 0x0f, 0x38, 0x00, 0xc1],
            &[0x66, 0x0f, 0x38, 0x04, 0xc1],
            &[0x66, 0x0f, 0x38, 0x0b, 0xc1],
            &[0x66, 0x0f, 0x38, 0x1c, 0xc1],
            &[0x66, 0x0f, 0x3a, 0x0f, 0xc1, 0x05],
            &[0x0f, 0x38, 0x00, 0xc1],
            &[0x0f, 0x3a, 0x0f, 0xc1, 0x03],
        ],
    },
    Feature {
        bit: 19,
        name: "SSE4.1",
        forms: &[
            &[0x66, 0x0f, 0x38, 0x10, 0xc1],
            &[0x66, 0x0f, 0x38, 0x17, 0xc1],
            &[0x66, 0x0f, 0x38, 0x2a, 0x01],
            &[0x66, 0x0f, 0x38, 0x41, 0xc1],
            &[0x66, 0x0f, 0x38, 0x3d, 0xc1],
            &[0x66, 0x0f, 0x3a, 0x08, 0xc1, 0x01],
            &[0x66, 0x0f, 0x3a, 0x0c, 0xc1, 0x05],
            &[0x66, 0x0f, 0x3a, 0x0e, 0xc1, 0x05],
            &[0x66, 0x0f, 0x3a, 0x14, 0xc1, 0x03],
            &[0x66, 0x0f, 0x3a, 0x16, 0xc1, 0x01],
            &[0x66, 0x0f, 0x3a, 0x17, 0xc1, 0x01],
            &[0x66, 0x0f, 0x3a, 0x20, 0xc1, 0x03],
            &[0x66, 0x0f, 0x3a, 0x21, 0xc1, 0x10],
            &[0x66, 0x0f, 0x3a, 0x22, 0xc1, 0x01],
            &[0x66, 0x0f, 0x3a, 0x40, 0xc1, 0xff],
            &[0x66, 0x0f, 0x3a, 0x42, 0xc1, 0x05],
        ],
    },
    Feature {
        bit: 20,
        name: "SSE4.2",
        forms: &[
            &[0x66, 0x0f, 0x38, 0x37, 0xc1],
            &[0xf2, 0x0f, 0x38, 0xf0, 0xc1],
            &[0xf2, 0x0f, 0x38, 0xf1, 0xc1],
            &[0x66, 0x0f, 0x3a, 0x60, 0xc1, 0x0c],
            &[0x66, 0x0f, 0x3a, 0x61, 0xc1, 0x0c],
            &[0x66, 0x0f, 0x3a, 0x62, 0xc1, 0x0c],
            &[0x66, 0x0f, 0x3a, 0x63, 0xc1, 0x0c],
        ],
    },
    Feature {
        bit: 23,
        name: "POPCNT",
        forms: &[&[0xf3, 0x0f, 0xb8, 0xc1]],
    },
];

/// Refuses, for the system profile's CPU (a Pentium III: x87, MMX, SSE,
/// FXSR, CMOV, CX8, TSC), an instruction of a later extension: VEX, the
/// 0F 38 and 0F 3A maps, the 66 and F2 forms of the SSE and MMX opcodes
/// (SSE2 and SSE3), the F3 forms SSE added none of, and the SSE2 fences,
/// CLFLUSH, MOVNTI, POPCNT and the 64-bit system calls.
///
/// # Errors
///
/// [`LiftError::NotInProfile`] for such an instruction.
pub fn pentium3_refuses(h: &crate::decode::Head) -> Result<(), LiftError> {
    use crate::decode::{Map, word};
    let (map, op) = (h.map(), h.opcode());
    let no = Err(LiftError::NotInProfile(map, op));
    if h.vex() || matches!(map, Map::M0f38 | Map::M0f3a) {
        return no;
    }
    if map != Map::M0f {
        return Ok(());
    }
    let simd = matches!(op, 0x10..=0x17 | 0x28..=0x2F | 0x50..=0x7F | 0xC2..=0xC6 | 0xD0..=0xFF);
    let sse_f3 = matches!(
        op,
        0x10 | 0x11 | 0x2A | 0x2C | 0x2D | 0x51..=0x53 | 0x58 | 0x59 | 0x5C..=0x5F | 0xC2
    );
    let modrm = h.modrm();
    let reg = (modrm >> 3) & 7;
    let refused = (simd && h.word & (word::OPSIZE | word::REPNE) != 0)
        || (simd && h.word & word::REP != 0 && !sse_f3)
        || matches!(op, 0x05 | 0x07 | 0x0D | 0xB8 | 0xC3)
        || (matches!(op, 0xBC | 0xBD) && h.word & word::REP != 0)
        || (op == 0xAE && modrm >> 6 == 3 && matches!(reg, 5 | 6))
        || (op == 0xAE && modrm >> 6 != 3 && reg >= 4)
        || (op == 0xC7 && reg >= 6);
    if refused { no } else { Ok(()) }
}

/// Whether every form of `f` lifts.
pub fn lifts(f: &Feature) -> bool {
    f.forms.iter().all(|b| lift_bytes(b, 0x1000).is_ok())
}

/// The bits of the features of `table` whose forms all lift.
fn bits(table: &[Feature]) -> u32 {
    table
        .iter()
        .filter(|f| lifts(f))
        .fold(0, |m, f| m | 1 << f.bit)
}

/// CPUID.1:EDX: the bits of the features whose forms all lift.
pub fn edx() -> u32 {
    bits(FEATURES)
}

/// CPUID.1:ECX: the bits of the features whose forms all lift.
pub fn ecx() -> u32 {
    bits(FEATURES_ECX)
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
    fn an_ecx_bit_is_set_exactly_when_all_its_forms_lift() {
        let ecx = ecx();
        for f in FEATURES_ECX {
            assert_eq!(ecx >> f.bit & 1 == 1, lifts(f), "{}", f.name);
        }
    }

    #[test]
    fn the_bits_are_distinct() {
        for table in [FEATURES, FEATURES_ECX] {
            let mut seen = 0u32;
            for f in table {
                assert_eq!(seen >> f.bit & 1, 0, "{}", f.name);
                seen |= 1 << f.bit;
            }
        }
    }
}
