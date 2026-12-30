use crate::Inst;

pub fn wave_index(i: &Inst, dst: usize) -> bool {
    use super::{WaveSize, definitions::scalar_effects};
    dst <= 107
        && i.name() == "S_BFE_U32"
        && i.field("SSRC1") == Some(255)
        && i.raw[1] == 0x40018
        && [WaveSize::Wave32, WaveSize::Wave64]
            .into_iter()
            .all(|size| scalar_effects(i, size) == (1 << dst, true))
}

pub fn typed_end(i: &Inst) -> Option<u16> {
    if i.encoding().name != "ENC_MTBUF"
        || !matches!(
            i.name(),
            "TBUFFER_LOAD_FORMAT_X"
                | "TBUFFER_LOAD_FORMAT_XY"
                | "TBUFFER_LOAD_FORMAT_XYZ"
                | "TBUFFER_LOAD_FORMAT_XYZW"
        )
        || i.raw[0] & 0xf003 != 0x2000
        || i.raw[1] >> 21 != 0x400
    {
        return None;
    }
    let width = match i.field("FORMAT")? {
        20..=22 | 27 | 28 | 56 | 57 | 60 | 61 => 4,
        62..=64 | 69 | 70 => 8,
        72..=74 => 12,
        75..=77 => 16,
        _ => return None,
    };
    Some(i.field("OFFSET")? as u16 + width)
}

pub fn integer(name: &str) -> bool {
    matches!(
        name,
        "V_MUL_HI_U32"
            | "V_LSHL_ADD_U32"
            | "V_ADD_LSHL_U32"
            | "V_LSHL_OR_B32"
            | "V_AND_OR_B32"
            | "V_BFI_B32"
            | "V_BFE_I32"
            | "V_OR3_B32"
            | "V_OR_B32"
            | "V_SUB_NC_U32"
            | "V_SUBREV_NC_U32"
            | "V_MIN_U32"
            | "V_BCNT_U32_B32"
            | "V_ASHRREV_I32"
            | "V_LSHRREV_B32"
            | "V_LSHLREV_B32"
            | "V_AND_B32"
            | "V_ADD_NC_U32"
    )
}

pub fn float(name: &str) -> bool {
    matches!(
        name,
        "V_ADD_F32"
            | "V_RSQ_F32"
            | "V_SIN_F32"
            | "V_COS_F32"
            | "V_MUL_F32"
            | "V_MIN_F32"
            | "V_MAX_F32"
            | "V_MED3_F32"
            | "V_SUB_F32"
            | "V_SUBREV_F32"
            | "V_MADAK_F32"
            | "V_MADMK_F32"
            | "V_TRUNC_F32"
            | "V_RNDNE_F32"
            | "V_FLOOR_F32"
            | "V_CVT_I32_F32"
            | "V_CVT_F32_I32"
            | "V_CVT_F32_U32"
            | "V_CVT_F32_UBYTE0"
            | "V_CVT_F32_UBYTE1"
            | "V_CVT_F32_UBYTE2"
            | "V_CVT_F32_UBYTE3"
            | "V_CVT_PKRTZ_F16_F32"
            | "V_CVT_F32_F16"
            | "V_CVT_F16_F32"
            | "V_MAX_F16"
    )
}

pub fn scalar(name: &str) -> Option<(usize, bool)> {
    match name {
        "S_NOR_B64" => Some((2, true)),
        "S_MIN_I32" | "S_ASHR_I32" | "S_BFE_I32" => Some((1, true)),
        "S_MOVK_I32" | "S_MULK_I32" | "S_MUL_I32" | "S_PACK_LL_B32_B16" | "S_BFM_B32" => {
            Some((1, false))
        }
        _ => None,
    }
}

pub fn partial(name: &str) -> bool {
    matches!(name, "V_MAX_F16" | "V_CVT_F16_F32")
}

pub fn plain(i: &Inst) -> bool {
    let enc = i.encoding().name;
    if matches!(i.name(), "V_RSQ_F32" | "V_SIN_F32" | "V_COS_F32") {
        return enc == "ENC_VOP1" && i.field("SRC0").is_some_and(|s| s >= 256);
    }
    let vop3 = matches!(enc, "ENC_VOP3" | "VOP3_INST_LITERAL");
    if (partial(i.name()) || i.name() == "V_CVT_F32_F16") && !vop3 {
        return false;
    }
    if vop3 {
        return i.raw[0] & 0xff00 == 0
            && i.raw[1] >> 27 == 0
            && [("SRC1", 9), ("SRC2", 18)]
                .into_iter()
                .all(|(field, shift)| {
                    i.op().operands.iter().any(|o| o.field == Some(field))
                        || matches!((i.raw[1] >> shift) & 511, 0 | 128)
                });
    }
    matches!(
        enc,
        "ENC_VOP1"
            | "ENC_VOP2"
            | "VOP1_INST_LITERAL"
            | "VOP2_INST_LITERAL"
            | "ENC_VOPC"
            | "VOPC_INST_LITERAL"
            | "ENC_SOPK"
            | "ENC_SOP2"
            | "SOP2_INST_LITERAL"
    )
}
