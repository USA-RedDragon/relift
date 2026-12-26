//! Name order of the catalog. HFS+ and case-folding HFSX compare names with
//! Apple's FastUnicodeCompare: every UTF-16 code unit is case folded,
//! ignorable code units are skipped, and NUL sorts after everything else.
//! Binary-compare HFSX compares the code units as they are.
//!
//! [`FOLD`] lists every code unit whose fold differs from itself, as runs
//! `(first, folded first, count)`; a folded first of 0 marks an ignorable run.
//! The values are those of `gLowerCaseTable` in `FastUnicodeCompare.c`, the
//! downloadable of Apple's Technical Note TN1150 "HFS Plus Volume Format",
//! re-encoded as runs; the note gives the routine for implementations to use.

use std::cmp::Ordering;

/// The runs of the case fold table: `(first, folded first, count)`.
pub static FOLD: &[(u16, u16, u16)] = &[
    (0x0000, 0xFFFF, 1),
    (0x0041, 0x0061, 26),
    (0x00C6, 0x00E6, 1),
    (0x00D0, 0x00F0, 1),
    (0x00D8, 0x00F8, 1),
    (0x00DE, 0x00FE, 1),
    (0x0110, 0x0111, 1),
    (0x0126, 0x0127, 1),
    (0x0132, 0x0133, 1),
    (0x013F, 0x0140, 1),
    (0x0141, 0x0142, 1),
    (0x014A, 0x014B, 1),
    (0x0152, 0x0153, 1),
    (0x0166, 0x0167, 1),
    (0x0181, 0x0253, 1),
    (0x0182, 0x0183, 1),
    (0x0184, 0x0185, 1),
    (0x0186, 0x0254, 1),
    (0x0187, 0x0188, 1),
    (0x0189, 0x0256, 2),
    (0x018B, 0x018C, 1),
    (0x018E, 0x01DD, 1),
    (0x018F, 0x0259, 1),
    (0x0190, 0x025B, 1),
    (0x0191, 0x0192, 1),
    (0x0193, 0x0260, 1),
    (0x0194, 0x0263, 1),
    (0x0196, 0x0269, 1),
    (0x0197, 0x0268, 1),
    (0x0198, 0x0199, 1),
    (0x019C, 0x026F, 1),
    (0x019D, 0x0272, 1),
    (0x019F, 0x0275, 1),
    (0x01A2, 0x01A3, 1),
    (0x01A4, 0x01A5, 1),
    (0x01A7, 0x01A8, 1),
    (0x01A9, 0x0283, 1),
    (0x01AC, 0x01AD, 1),
    (0x01AE, 0x0288, 1),
    (0x01B1, 0x028A, 2),
    (0x01B3, 0x01B4, 1),
    (0x01B5, 0x01B6, 1),
    (0x01B7, 0x0292, 1),
    (0x01B8, 0x01B9, 1),
    (0x01BC, 0x01BD, 1),
    (0x01C4, 0x01C6, 1),
    (0x01C5, 0x01C6, 1),
    (0x01C7, 0x01C9, 1),
    (0x01C8, 0x01C9, 1),
    (0x01CA, 0x01CC, 1),
    (0x01CB, 0x01CC, 1),
    (0x01E4, 0x01E5, 1),
    (0x01F1, 0x01F3, 1),
    (0x01F2, 0x01F3, 1),
    (0x0391, 0x03B1, 17),
    (0x03A3, 0x03C3, 7),
    (0x03E2, 0x03E3, 1),
    (0x03E4, 0x03E5, 1),
    (0x03E6, 0x03E7, 1),
    (0x03E8, 0x03E9, 1),
    (0x03EA, 0x03EB, 1),
    (0x03EC, 0x03ED, 1),
    (0x03EE, 0x03EF, 1),
    (0x0402, 0x0452, 1),
    (0x0404, 0x0454, 3),
    (0x0408, 0x0458, 4),
    (0x040F, 0x045F, 1),
    (0x0410, 0x0430, 9),
    (0x041A, 0x043A, 22),
    (0x0460, 0x0461, 1),
    (0x0462, 0x0463, 1),
    (0x0464, 0x0465, 1),
    (0x0466, 0x0467, 1),
    (0x0468, 0x0469, 1),
    (0x046A, 0x046B, 1),
    (0x046C, 0x046D, 1),
    (0x046E, 0x046F, 1),
    (0x0470, 0x0471, 1),
    (0x0472, 0x0473, 1),
    (0x0474, 0x0475, 1),
    (0x0478, 0x0479, 1),
    (0x047A, 0x047B, 1),
    (0x047C, 0x047D, 1),
    (0x047E, 0x047F, 1),
    (0x0480, 0x0481, 1),
    (0x0490, 0x0491, 1),
    (0x0492, 0x0493, 1),
    (0x0494, 0x0495, 1),
    (0x0496, 0x0497, 1),
    (0x0498, 0x0499, 1),
    (0x049A, 0x049B, 1),
    (0x049C, 0x049D, 1),
    (0x049E, 0x049F, 1),
    (0x04A0, 0x04A1, 1),
    (0x04A2, 0x04A3, 1),
    (0x04A4, 0x04A5, 1),
    (0x04A6, 0x04A7, 1),
    (0x04A8, 0x04A9, 1),
    (0x04AA, 0x04AB, 1),
    (0x04AC, 0x04AD, 1),
    (0x04AE, 0x04AF, 1),
    (0x04B0, 0x04B1, 1),
    (0x04B2, 0x04B3, 1),
    (0x04B4, 0x04B5, 1),
    (0x04B6, 0x04B7, 1),
    (0x04B8, 0x04B9, 1),
    (0x04BA, 0x04BB, 1),
    (0x04BC, 0x04BD, 1),
    (0x04BE, 0x04BF, 1),
    (0x04C3, 0x04C4, 1),
    (0x04C7, 0x04C8, 1),
    (0x04CB, 0x04CC, 1),
    (0x0531, 0x0561, 38),
    (0x10A0, 0x10D0, 38),
    (0x200C, 0x0000, 4),
    (0x202A, 0x0000, 5),
    (0x206A, 0x0000, 6),
    (0x2160, 0x2170, 16),
    (0xFEFF, 0x0000, 1),
    (0xFF21, 0xFF41, 26),
];

/// The case fold of code unit `c`: 0 for an ignorable code unit, 0xFFFF for
/// NUL.
pub fn fold(c: u16) -> u16 {
    let i = FOLD.partition_point(|&(first, _, _)| first <= c);
    let Some(&(first, to, count)) = i.checked_sub(1).and_then(|i| FOLD.get(i)) else {
        return c;
    };
    let k = c - first;
    if k >= count {
        c
    } else if to == 0 {
        0
    } else {
        to + k
    }
}

/// FastUnicodeCompare: the order of names `a` and `b` on HFS+ and on
/// case-folding HFSX.
pub fn compare_folded(a: &[u16], b: &[u16]) -> Ordering {
    let a = a.iter().map(|&c| fold(c)).filter(|&c| c != 0);
    let b = b.iter().map(|&c| fold(c)).filter(|&c| c != 0);
    a.cmp(b)
}

/// The order of names `a` and `b` on binary-compare HFSX: code unit by code
/// unit, a prefix first.
pub fn compare_binary(a: &[u16], b: &[u16]) -> Ordering {
    a.cmp(b)
}

/// `keyCompareType` of an HFSX catalog: case folding.
pub const CASE_FOLDING: u8 = 0xCF;
/// `keyCompareType` of an HFSX catalog: binary compare.
pub const BINARY_COMPARE: u8 = 0xBC;

/// How a volume orders the names of its catalog.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum NameOrder {
    /// Case-insensitive FastUnicodeCompare (HFS+, HFSX `0xCF`).
    CaseFolding,
    /// Code unit order (HFSX `0xBC`).
    Binary,
}

impl NameOrder {
    /// The order of names `a` and `b`.
    pub fn compare(self, a: &[u16], b: &[u16]) -> Ordering {
        match self {
            NameOrder::CaseFolding => compare_folded(a, b),
            NameOrder::Binary => compare_binary(a, b),
        }
    }

    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            NameOrder::CaseFolding => "case-folding",
            NameOrder::Binary => "binary",
        }
    }
}
