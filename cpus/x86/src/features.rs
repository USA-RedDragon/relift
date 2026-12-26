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

/// Refuses, for the AMD Jaguar of the PlayStation 4 (x86-64 with SSE4.2,
/// SSE4a, AVX, F16C, BMI1, MOVBE, AES, PCLMULQDQ, POPCNT and LZCNT), an
/// instruction of an extension Jaguar does not have: AVX2 (the VEX.256
/// integer forms, broadcasts from a register, permutes, variable shifts,
/// masked integer moves, gathers, VINSERTI128, VEXTRACTI128, VPERM2I128,
/// VPBLENDD), FMA3, BMI2, ADX, the VEX.256 forms of AES and PCLMULQDQ,
/// SHA, GFNI, RDRAND, RDSEED, RDPID, CLFLUSHOPT and XSAVEC.
///
/// # Errors
///
/// [`LiftError::NotInProfile`] for such an instruction.
pub fn jaguar_refuses(h: &crate::decode::Head) -> Result<(), LiftError> {
    use crate::decode::{Map, word};
    let (map, op) = (h.map(), h.opcode());
    let no = Err(LiftError::NotInProfile(map, op));
    let modrm = h.modrm();
    let reg = (modrm >> 3) & 7;
    let mem = modrm >> 6 != 3;
    let p66 = h.word & word::OPSIZE != 0;
    let f3 = h.word & word::REP != 0;
    let f2 = h.word & word::REPNE != 0;
    let refused = if h.vex() {
        let wide = h.word & word::VEX_L != 0;
        match map {
            Map::M0f => {
                wide && p66
                    && matches!(
                        op,
                        0x60..=0x6D | 0x70..=0x76 | 0xD1..=0xD5 | 0xD7..=0xDF | 0xE0..=0xE5
                            | 0xE8..=0xEF | 0xF1..=0xF6 | 0xF8..=0xFE
                    )
                    || wide && (f2 || f3) && op == 0x70
            }
            Map::M0f38 => {
                matches!(op, 0x16 | 0x36 | 0x45..=0x47 | 0x58..=0x5A | 0x78 | 0x79 | 0x8C | 0x8E)
                    || matches!(op, 0x90..=0x93 | 0x96..=0x9F | 0xA6..=0xAF | 0xB6..=0xBF)
                    || (matches!(op, 0x18 | 0x19) && !mem)
                    || (op == 0xF5 || op == 0xF6)
                    || (op == 0xF7 && (p66 || f2 || f3))
                    || (wide && matches!(op, 0xDB..=0xDF))
                    || (wide
                        && p66
                        && matches!(
                            op,
                            0x00..=0x0B | 0x1C..=0x1E | 0x20..=0x25 | 0x28..=0x2B | 0x30..=0x35
                                | 0x37..=0x40
                        ))
            }
            Map::M0f3a => {
                matches!(
                    op,
                    0x00 | 0x01 | 0x02 | 0x38 | 0x39 | 0x46 | 0xF0 | 0xCE | 0xCF
                ) || (wide && matches!(op, 0x0E | 0x0F | 0x42 | 0x44 | 0x4C | 0xDF))
            }
            _ => false,
        }
    } else {
        match map {
            Map::M0f38 => {
                (op == 0xF6 && (p66 || f3)) || matches!(op, 0xC8..=0xCD) || (op == 0xCF && p66)
            }
            Map::M0f3a => matches!(op, 0xCC | 0xCE | 0xCF),
            Map::M0f => {
                (op == 0xC7 && !mem && reg >= 6)
                    || (op == 0xC7 && mem && reg == 4)
                    || (op == 0xAE && p66 && mem && reg == 7)
            }
            _ => false,
        }
    };
    if refused { no } else { Ok(()) }
}

/// Refuses, for the AMD Zen 2 of the PlayStation 5 (Jaguar's extensions
/// plus AVX2, FMA3, BMI2, ADX, SHA, RDRAND, RDSEED, RDPID, CLFLUSHOPT, CLWB
/// and XSAVEC), an instruction of an extension Zen 2 does not have:
/// AVX-VNNI, AVX-IFMA, AVX-NE-CONVERT, AMX, CMPccXADD, GFNI, the VEX.256
/// forms of AES and PCLMULQDQ (VAES, VPCLMULQDQ), MOVDIRI, MOVDIR64B,
/// ENQCMD and Key Locker. EVEX (AVX-512) is not decoded at all.
///
/// # Errors
///
/// [`LiftError::NotInProfile`] for such an instruction.
pub fn zen2_refuses(h: &crate::decode::Head) -> Result<(), LiftError> {
    use crate::decode::{Map, word};
    let (map, op) = (h.map(), h.opcode());
    let no = Err(LiftError::NotInProfile(map, op));
    let p66 = h.word & word::OPSIZE != 0;
    let f3 = h.word & word::REP != 0;
    let refused = if h.vex() {
        let wide = h.word & word::VEX_L != 0;
        match map {
            Map::M0f38 => {
                matches!(
                    op,
                    0x49 | 0x4B | 0x50..=0x53 | 0x5C | 0x5E | 0x72 | 0xB0 | 0xB1 | 0xB4 | 0xB5
                ) || matches!(op, 0xCF | 0xDA | 0xE0..=0xEF)
                    || (wide && matches!(op, 0xDC..=0xDF))
            }
            Map::M0f3a => matches!(op, 0xCE | 0xCF | 0xDE) || (wide && op == 0x44),
            _ => false,
        }
    } else {
        match map {
            Map::M0f38 => {
                (op == 0xCF && p66)
                    || matches!(op, 0xF8 | 0xF9)
                    || (f3 && matches!(op, 0xD8..=0xDF | 0xFA | 0xFB))
            }
            Map::M0f3a => p66 && matches!(op, 0xCE | 0xCF),
            _ => false,
        }
    };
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

    const JAGUAR_HAS: &[(&str, &[u8])] = &[
        ("vaddps ymm", &[0xC5, 0xF4, 0x58, 0xC2]),
        ("vmovdqa ymm load", &[0xC5, 0xFD, 0x6F, 0x00]),
        ("vmovdqu ymm load", &[0xC5, 0xFE, 0x6F, 0x00]),
        ("vpaddd xmm", &[0xC5, 0xF1, 0xFE, 0xC2]),
        ("vpshufd xmm", &[0xC5, 0xF9, 0x70, 0xC1, 0x1B]),
        (
            "vbroadcastss ymm from memory",
            &[0xC4, 0xE2, 0x7D, 0x18, 0x00],
        ),
        ("vpermilps ymm", &[0xC4, 0xE2, 0x75, 0x0C, 0xC2]),
        ("vptest ymm", &[0xC4, 0xE2, 0x7D, 0x17, 0xC1]),
        ("vperm2f128", &[0xC4, 0xE3, 0x75, 0x06, 0xC2, 0x01]),
        ("vcvtph2ps ymm", &[0xC4, 0xE2, 0x7D, 0x13, 0xC1]),
        ("andn", &[0xC4, 0xE2, 0x60, 0xF2, 0xC1]),
        ("bextr", &[0xC4, 0xE2, 0x60, 0xF7, 0xC1]),
        ("tzcnt", &[0xF3, 0x0F, 0xBC, 0xC1]),
        ("popcnt", &[0xF3, 0x0F, 0xB8, 0xC1]),
        ("movbe", &[0x0F, 0x38, 0xF0, 0x01]),
        ("crc32", &[0xF2, 0x0F, 0x38, 0xF1, 0xC1]),
        ("aesenc", &[0x66, 0x0F, 0x38, 0xDC, 0xC1]),
        ("vaesenc xmm", &[0xC4, 0xE2, 0x71, 0xDC, 0xC2]),
        ("vpclmulqdq xmm", &[0xC4, 0xE3, 0x71, 0x44, 0xC2, 0x00]),
        ("extrq", &[0x66, 0x0F, 0x79, 0xC1]),
        ("clflush", &[0x0F, 0xAE, 0x38]),
        ("xsaveopt [rax]", &[0x0F, 0xAE, 0x30]),
    ];

    const JAGUAR_LACKS: &[(&str, &[u8])] = &[
        ("vpaddd ymm", &[0xC5, 0xF5, 0xFE, 0xC2]),
        ("vpshufd ymm", &[0xC5, 0xFD, 0x70, 0xC1, 0x1B]),
        ("vpbroadcastd", &[0xC4, 0xE2, 0x7D, 0x58, 0xC1]),
        (
            "vbroadcastss ymm from a register",
            &[0xC4, 0xE2, 0x7D, 0x18, 0xC1],
        ),
        ("vpsllvd", &[0xC4, 0xE2, 0x71, 0x47, 0xC2]),
        ("vpgatherdd", &[0xC4, 0xE2, 0x71, 0x90, 0x04, 0x88]),
        ("vfmadd231ps", &[0xC4, 0xE2, 0x71, 0xB8, 0xC2]),
        ("vpermq", &[0xC4, 0xE3, 0xFD, 0x00, 0xC1, 0x1B]),
        ("vinserti128", &[0xC4, 0xE3, 0x75, 0x38, 0xC2, 0x01]),
        ("vperm2i128", &[0xC4, 0xE3, 0x75, 0x46, 0xC2, 0x01]),
        ("bzhi", &[0xC4, 0xE2, 0x70, 0xF5, 0xC1]),
        ("pdep", &[0xC4, 0xE2, 0x73, 0xF5, 0xC1]),
        ("mulx", &[0xC4, 0xE2, 0x73, 0xF6, 0xC1]),
        ("shlx", &[0xC4, 0xE2, 0x71, 0xF7, 0xC1]),
        ("rorx", &[0xC4, 0xE3, 0x7B, 0xF0, 0xC1, 0x05]),
        ("adcx", &[0x66, 0x0F, 0x38, 0xF6, 0xC1]),
        ("adox", &[0xF3, 0x0F, 0x38, 0xF6, 0xC1]),
        ("vaesenc ymm", &[0xC4, 0xE2, 0x75, 0xDC, 0xC2]),
        ("sha1rnds4", &[0x0F, 0x3A, 0xCC, 0xC1, 0x00]),
        ("sha256rnds2", &[0x0F, 0x38, 0xCB, 0xC1]),
        ("rdrand", &[0x0F, 0xC7, 0xF0]),
        ("rdseed", &[0x0F, 0xC7, 0xF8]),
        ("clflushopt", &[0x66, 0x0F, 0xAE, 0x38]),
        ("xsavec [rax]", &[0x0F, 0xC7, 0x20]),
    ];

    const ZEN2_LACKS: &[(&str, &[u8])] = &[
        ("vpdpbusd (AVX-VNNI)", &[0xC4, 0xE2, 0x71, 0x50, 0xC2]),
        ("vpmadd52luq (AVX-IFMA)", &[0xC4, 0xE2, 0xF1, 0xB4, 0xC2]),
        ("tileloadd (AMX)", &[0xC4, 0xE2, 0x7B, 0x4B, 0x04, 0x08]),
        ("cmpoxadd", &[0xC4, 0xE2, 0x71, 0xE0, 0x00]),
        ("gf2p8mulb", &[0x66, 0x0F, 0x38, 0xCF, 0xC1]),
        ("vgf2p8mulb xmm", &[0xC4, 0xE2, 0x71, 0xCF, 0xC2]),
        ("gf2p8affineqb", &[0x66, 0x0F, 0x3A, 0xCE, 0xC1, 0x00]),
        ("vaesenc ymm", &[0xC4, 0xE2, 0x75, 0xDC, 0xC2]),
        ("vpclmulqdq ymm", &[0xC4, 0xE3, 0x75, 0x44, 0xC2, 0x00]),
        ("movdiri", &[0x0F, 0x38, 0xF9, 0x01]),
        ("movdir64b", &[0x66, 0x0F, 0x38, 0xF8, 0x01]),
        ("aesenc128kl", &[0xF3, 0x0F, 0x38, 0xDC, 0x01]),
    ];

    fn zen2(bytes: &[u8]) -> Result<(), LiftError> {
        let h = crate::decode::head_in(bytes, crate::decode::Mode::Long).expect("decodes");
        zen2_refuses(&h)
    }

    #[test]
    fn zen2_keeps_jaguars_extensions_and_its_own() {
        for (name, bytes) in JAGUAR_HAS.iter().chain(JAGUAR_LACKS) {
            if *name == "vaesenc ymm" {
                continue;
            }
            assert!(zen2(bytes).is_ok(), "{name} refused");
        }
    }

    #[test]
    fn zen2_refuses_later_extensions() {
        for (name, bytes) in ZEN2_LACKS {
            assert!(
                matches!(zen2(bytes), Err(LiftError::NotInProfile(..))),
                "{name} accepted"
            );
        }
    }

    #[test]
    fn the_zen2_frontend_refuses_at_lift_time() {
        use relift_guest::Frontend;
        let f = crate::X64::zen2();
        assert!(f.lift(&[0xC5, 0xF5, 0xFE, 0xC2], 0x1000).is_ok());
        assert!(f.lift(&[0xC4, 0xE2, 0x73, 0xF6, 0xC1], 0x1000).is_ok());
        assert!(f.lift(&[0xC4, 0xE2, 0x75, 0xDC, 0xC2], 0x1000).is_err());
        assert!(
            crate::X64::jaguar()
                .lift(&[0xC4, 0xE2, 0x73, 0xF6, 0xC1], 0x1000)
                .is_err()
        );
    }

    fn jaguar(bytes: &[u8]) -> Result<(), LiftError> {
        let h = crate::decode::head_in(bytes, crate::decode::Mode::Long).expect("decodes");
        jaguar_refuses(&h)
    }

    #[test]
    fn jaguar_keeps_its_own_extensions() {
        for (name, bytes) in JAGUAR_HAS {
            assert!(jaguar(bytes).is_ok(), "{name} refused");
        }
    }

    #[test]
    fn jaguar_refuses_later_extensions() {
        for (name, bytes) in JAGUAR_LACKS {
            assert!(
                matches!(jaguar(bytes), Err(LiftError::NotInProfile(..))),
                "{name} accepted"
            );
        }
    }

    #[test]
    fn the_jaguar_frontend_refuses_at_lift_time() {
        use relift_guest::Frontend;
        let f = crate::X64::jaguar();
        assert!(f.lift(&[0xC5, 0xF4, 0x58, 0xC2], 0x1000).is_ok());
        assert!(f.lift(&[0xC5, 0xF5, 0xFE, 0xC2], 0x1000).is_err());
        assert!(crate::X64.lift(&[0xC5, 0xF5, 0xFE, 0xC2], 0x1000).is_ok());
    }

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
