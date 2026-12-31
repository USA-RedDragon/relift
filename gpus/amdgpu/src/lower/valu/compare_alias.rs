//! FAST Wave64 scalar mask overlap. RDNA 2 §6.2.4 gives no guarantee.
//! Captures 6e2d6185133065f4 and 81d014383b6fd315 used a PC gfx1036, not a PS5.
//! Both matched disjoint sources under full and split EXEC. Never
//! combine independently measured predicates, selectors and register roles.

use super::{Inst, Tx, VCC_LO};
use Encoding::{Compact, Explicit, Implicit, Wide};
use Source::{Abs, Both, Float, High, Low, Neg, Scalar, Selected, Vcc, Vector, Zero};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Encoding {
    Compact,
    Implicit,
    Explicit,
    Wide,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Source {
    Low,
    High,
    Both,
    Scalar,
    Vcc,
    Vector,
    Abs,
    Neg,
    Selected,
    Zero,
    Float,
}

/// Each added SDWA combination had a low-word reread discriminator.
/// Selected is an unmodified VGPR byte or word; BYTE_2 EQ_U32 with
/// implicit Low on the left was already in the first capture.
const SELECTED_U32: &[&str] = &["LT_U32", "EQ_U32", "LE_U32", "GT_U32", "NE_U32", "GE_U32"];
const RIGHT_ZERO: &[&str] = &[
    "EQ_F32", "LG_F32", "O_F32", "U_F32", "NGE_F32", "NLG_F32", "NLT_F32",
];
const LEFT_ZERO: &[&str] = &[
    "LT_F32", "LE_F32", "GT_F32", "LG_F32", "GE_F32", "O_F32", "U_F32", "NLG_F32", "NGT_F32",
    "NLE_F32", "NLT_F32",
];

/// Encoding, ordered source roles and exact V_CMP predicates. Low and
/// High are relative to the output; Scalar and Vcc are disjoint from it.
const FORMS: &[(Encoding, Source, Source, &[&str])] = &[
    (Implicit, Abs, High, &["LT_F32"]),
    (
        Implicit,
        Abs,
        Low,
        &["GT_F32", "LE_F32", "LT_F32", "NLT_F32"],
    ),
    (Implicit, Float, High, &["EQ_F32", "NEQ_F32"]),
    (Implicit, Float, Low, &["EQ_F32", "LT_F32", "NLT_F32"]),
    (Implicit, High, Float, &["GT_F32", "LT_F32"]),
    (Implicit, High, Low, &["EQ_F32", "GE_F32"]),
    (Implicit, High, Scalar, &["EQ_F32"]),
    (
        Implicit,
        High,
        Zero,
        &["GE_F16", "GE_F32", "GT_F32", "NGT_F32"],
    ),
    (Implicit, Low, Selected, SELECTED_U32),
    (Implicit, Selected, Low, SELECTED_U32),
    (Implicit, Low, Zero, RIGHT_ZERO),
    (Implicit, Zero, Low, LEFT_ZERO),
    (Implicit, Low, Vector, &["NLT_F32"]),
    (Implicit, Low, Float, &["GT_F32", "LT_F32", "NLT_F32"]),
    (Implicit, Low, High, &["GE_F32", "LT_F32", "NEQ_F32"]),
    (
        Implicit,
        Low,
        Scalar,
        &["EQ_F32", "LT_F32", "NEQ_F32", "NLT_F32"],
    ),
    (
        Implicit,
        Low,
        Zero,
        &["GE_F16", "GE_F32", "GT_F32", "LE_F32", "LT_F32", "NGT_F32"],
    ),
    (Implicit, Neg, Low, &["LE_F32"]),
    (Implicit, Scalar, High, &["GT_U32"]),
    (
        Implicit,
        Scalar,
        Low,
        &["GE_F32", "GT_F32", "LE_F32", "NLT_F32"],
    ),
    (Implicit, Vector, High, &["NGT_F32"]),
    (Implicit, Vector, Low, &["NGE_F32", "NGT_F32", "NLT_F32"]),
    (Implicit, Zero, High, &["EQ_F32", "NEQ_F32", "NE_U32"]),
    (Implicit, Zero, Low, &["EQ_F32", "NE_U32"]),
    (Explicit, Low, Selected, SELECTED_U32),
    (Explicit, Selected, Low, SELECTED_U32),
    (Explicit, Low, Zero, RIGHT_ZERO),
    (Explicit, Zero, Low, LEFT_ZERO),
    (Explicit, Abs, Low, &["GE_F32", "GT_F32", "LE_F32"]),
    (Explicit, Float, High, &["EQ_F32", "EQ_U32", "NEQ_F32"]),
    (Explicit, Float, Low, &["EQ_F32", "NEQ_F32", "NLT_F32"]),
    (Explicit, High, Float, &["GT_F32"]),
    (Explicit, High, Low, &["EQ_F32"]),
    (Explicit, High, Vector, &["GT_F32", "LT_F32"]),
    (Explicit, High, Zero, &["GT_F32"]),
    (Explicit, Low, Float, &["GT_F32", "NLT_F32"]),
    (Explicit, Low, Scalar, &["EQ_F32", "NLT_F32"]),
    (
        Explicit,
        Low,
        Vector,
        &["EQ_F32", "GE_F16", "GE_F32", "GT_F32", "LT_F32", "NLT_F32"],
    ),
    (
        Explicit,
        Low,
        Zero,
        &["GE_F32", "GT_F32", "LE_F32", "LT_F32", "NGT_F32"],
    ),
    (Explicit, Scalar, High, &["GT_F32"]),
    (Explicit, Scalar, Low, &["GE_F32", "GT_F32", "NLT_F32"]),
    (Explicit, Vcc, Low, &["GE_F32", "NEQ_F32"]),
    (Explicit, Vector, Low, &["NGT_F32", "NLT_F32"]),
    (Explicit, Zero, High, &["EQ_F32", "NEQ_F32"]),
    (Explicit, Zero, Low, &["EQ_F32", "EQ_U32", "NEQ_F32"]),
    (Wide, Both, Scalar, &["NE_U64"]),
    (Compact, High, Vector, &["GE_F32", "GT_F32", "LT_F32"]),
    (
        Compact,
        Low,
        Vector,
        &["EQ_F32", "GE_F32", "GT_F32", "LT_F32"],
    ),
];

fn sdwa(d: u32, code: u32, controls: u32) -> Option<Source> {
    Some(match (controls, code) {
        (6, _) => Vector,
        (38, _) => Abs,
        (22, _) => Neg,
        (0..=5, _) => Selected,
        (0x86, r) if r == d => Low,
        (0x86, r) if r == d + 1 => High,
        (0x86, 0..=105) => Scalar,
        (0x86, 106 | 107) => Vcc,
        (0x86, 128) => Zero,
        (0x86, 240..=248) => Float,
        _ => return None,
    })
}

fn roles(i: &Inst, d: u32) -> Option<(Encoding, Source, Source)> {
    let [w, z, ..] = i.raw;
    match i.encoding().name {
        "ENC_VOPC" if d == VCC_LO => match w & 511 {
            106 => Some((Compact, Low, Vector)),
            107 => Some((Compact, High, Vector)),
            _ => None,
        },
        "VOPC_VOP_SDWA_SDST_ENC" => {
            let form = match z >> 8 & 255 {
                0 if d == VCC_LO => Implicit,
                field if d < VCC_LO && field == 128 + d => Explicit,
                _ => return None,
            };
            let a = sdwa(d, z & 255, z >> 16 & 255)?;
            let b = sdwa(d, w >> 9 & 255, z >> 24)?;
            Some((form, a, b))
        }
        "ENC_VOP3" if d == VCC_LO && w & 0xff00 == 0 && z & 511 == d && z >> 18 == 0 => {
            let rhs = z >> 9 & 511;
            (rhs < VCC_LO && rhs.is_multiple_of(2)).then_some((Wide, Both, Scalar))
        }
        _ => None,
    }
}

/// RDNA 2 §6.2.4 leaves the low-word reread unpredictable. Only this
/// explicit gfx1036 observation is used for depth-mask projection.
pub(in crate::lower) fn depth_gt_zero(i: &Inst) -> Option<u32> {
    let d = i.field("SDST")?;
    (i.isa == crate::Isa::Ps5
        && i.name() == "V_CMP_GT_F32"
        && d.is_multiple_of(2)
        && measured(i, d) == Some((Explicit, Low, Zero)))
    .then_some(d)
}

/// Compact low-word overlap matched disjoint sources on gfx1036, not tested on PS5.
pub(in crate::lower) fn discard_ge_low(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.name() == "V_CMP_GE_F32"
        && measured(i, VCC_LO) == Some((Compact, Low, Vector))
}

/// Called only after the existing Wave64 destination and overlap checks.
/// Uniform sources are captured before the lane loop publishes either word.
pub(super) fn accepts(t: &Tx, i: &Inst, d: u32) -> bool {
    if !t.fast_compare_alias
        || !t.flush
        || t.ieee
        || t.half_mode != 0xc0
        || t.compute_sdwa_dx10_clamp != Some(true)
        || i.isa != crate::Isa::Ps5
    {
        return false;
    }
    measured(i, d).is_some()
}

fn measured(i: &Inst, d: u32) -> Option<(Encoding, Source, Source)> {
    let predicate = i.name().strip_prefix("V_CMP_")?;
    let shape = roles(i, d)?;
    FORMS
        .iter()
        .any(|&(enc, a, b, ops)| (enc, a, b) == shape && ops.contains(&predicate))
        .then_some(shape)
}
