use super::CheckedSite;

impl CheckedSite {
    /// Host table operation order. Output selectors: low, SCC and high.
    pub const MATH_OPS: &[(&str, u8)] = &[
        ("S_ADD_U32", 0),
        ("S_ADD_U32", 1),
        ("S_ADDC_U32", 0),
        ("S_ADDC_U32", 1),
        ("S_AND_B32", 0),
        ("S_LSHL_B32", 0),
        ("S_MUL_I32", 0),
        ("S_ADD_I32", 0),
        ("S_LSHR_B32", 0),
        ("S_PACK_LL_B32_B16", 0),
        ("S_MULK_I32", 0),
        ("S_ADDK_I32", 0),
        ("S_LSHL4_ADD_U32", 0),
        ("S_LSHL2_ADD_U32", 0),
        ("S_BFE_U32", 0),
        ("S_FF1_I32_B32", 0),
        ("S_OR_B32", 0),
        ("S_XOR_B32", 0),
        ("S_MIN_U32", 0),
        ("S_LSHL_B64", 0),
        ("S_BFM_B32", 0),
        ("S_MIN_I32", 0),
        ("S_MAX_I32", 0),
        ("S_SUB_I32", 0),
        ("S_LSHL3_ADD_U32", 0),
        ("S_MAX_U32", 0),
        ("S_BITSET0_B32", 0),
        ("S_LSHL_B64", 2),
    ];
}
