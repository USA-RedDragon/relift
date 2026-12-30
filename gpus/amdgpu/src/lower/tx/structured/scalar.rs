use crate::Inst;

mod uniform;

pub(super) struct Data {
    pub reads: Vec<u32>,
    pub writes: u128,
    pub needs_scc: bool,
    pub sets_scc: bool,
}

pub(super) fn decode(i: &Inst) -> Option<Data> {
    let w = i.raw[0];
    let dst = w >> 16 & 127;
    let a = w & 255;
    let b = w >> 8 & 255;
    let name = i.name();
    let mut writes = 1u128 << dst;
    let mut needs_scc = false;
    let mut sets_scc = false;
    let reads = match name {
        "S_MOVK_I32" => vec![],
        "S_MULK_I32" => vec![dst],
        "S_MOV_B32" if dst != 124 && dst != 126 && a != 126 => vec![a],
        "S_MOV_B64" if dst <= 106 && dst.is_multiple_of(2) && a >= 128 => {
            writes = 3 << dst;
            vec![a]
        }
        "S_BITCMP0_B32" | "S_BITCMP1_B32" | "S_CMP_EQ_I32" | "S_CMP_LG_I32" | "S_CMP_GT_I32"
        | "S_CMP_GE_I32" | "S_CMP_LT_I32" | "S_CMP_LE_I32" | "S_CMP_EQ_U32" | "S_CMP_LG_U32"
        | "S_CMP_GT_U32" | "S_CMP_GE_U32" | "S_CMP_LT_U32" | "S_CMP_LE_U32" => {
            writes = 0;
            sets_scc = true;
            vec![a, b]
        }
        "S_CSELECT_B32" | "S_ADDC_U32" | "S_SUBB_U32" => {
            needs_scc = true;
            sets_scc = name != "S_CSELECT_B32";
            vec![a, b]
        }
        "S_MUL_I32" | "S_BFM_B32" | "S_PACK_LL_B32_B16" => vec![a, b],
        "S_ADD_U32" | "S_SUB_U32" | "S_ADD_I32" | "S_SUB_I32" | "S_MIN_U32" | "S_MAX_U32"
        | "S_MIN_I32" | "S_MAX_I32" | "S_AND_B32" | "S_OR_B32" | "S_XOR_B32" | "S_ANDN2_B32"
        | "S_ORN2_B32" | "S_NAND_B32" | "S_NOR_B32" | "S_XNOR_B32" | "S_LSHL_B32"
        | "S_LSHR_B32" | "S_ASHR_I32" | "S_BFE_U32" | "S_BFE_I32" | "S_ABSDIFF_I32"
        | "S_LSHL1_ADD_U32" | "S_LSHL2_ADD_U32" | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32" => {
            sets_scc = true;
            vec![a, b]
        }
        _ => return uniform::decode(i),
    };
    Some(Data {
        reads,
        writes,
        needs_scc,
        sets_scc,
    })
}
