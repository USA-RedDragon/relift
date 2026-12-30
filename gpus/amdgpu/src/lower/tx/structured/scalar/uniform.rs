//! Complete the scalar-only cases of the existing SALU lowering. Both halves
//! of every register pair must pass Facts::source, including a previous
//! destination read by a conditional move, bit update or SOPK instruction.

use super::{Data, Inst};

pub(super) fn decode(i: &Inst) -> Option<Data> {
    let name = i.name();
    let sets_scc = match name {
        "S_CMP_EQ_U64" | "S_CMP_LG_U64" | "S_BITCMP0_B64" | "S_BITCMP1_B64" | "S_ADDK_I32"
        | "S_NOT_B32" | "S_NOT_B64" | "S_ABS_I32" | "S_BCNT0_I32_B32" | "S_BCNT0_I32_B64"
        | "S_BCNT1_I32_B32" | "S_BCNT1_I32_B64" | "S_AND_B64" | "S_OR_B64" | "S_XOR_B64"
        | "S_ANDN2_B64" | "S_ORN2_B64" | "S_NAND_B64" | "S_NOR_B64" | "S_XNOR_B64"
        | "S_LSHL_B64" | "S_LSHR_B64" | "S_ASHR_I64" | "S_BFE_I64" | "S_BFE_U64" => true,
        n if n.starts_with("S_CMPK_") && (n.ends_with("_I32") || n.ends_with("_U32")) => true,
        "S_MOV_B64"
        | "S_CMOV_B32"
        | "S_CMOV_B64"
        | "S_CMOVK_I32"
        | "S_CSELECT_B64"
        | "S_BREV_B32"
        | "S_BREV_B64"
        | "S_FF0_I32_B32"
        | "S_FF0_I32_B64"
        | "S_FF1_I32_B32"
        | "S_FF1_I32_B64"
        | "S_FLBIT_I32_B32"
        | "S_FLBIT_I32_B64"
        | "S_FLBIT_I32"
        | "S_FLBIT_I32_I64"
        | "S_SEXT_I32_I8"
        | "S_SEXT_I32_I16"
        | "S_BITSET0_B32"
        | "S_BITSET0_B64"
        | "S_BITSET1_B32"
        | "S_BITSET1_B64"
        | "S_BITREPLICATE_B64_B32"
        | "S_BFM_B64"
        | "S_MUL_HI_I32"
        | "S_MUL_HI_U32"
        | "S_PACK_LH_B32_B16"
        | "S_PACK_HH_B32_B16" => false,
        _ => return None,
    };
    let cmp = name.starts_with("S_CMP") || name.starts_with("S_BITCMP");
    let needs_scc = name.starts_with("S_CMOV") || name == "S_CSELECT_B64";
    let old = name.starts_with("S_CMOV") || name.starts_with("S_BITSET") || name == "S_ADDK_I32";
    let mut reads = Vec::new();
    let mut writes = 0;
    for operand in i.op().operands {
        let Some(field @ ("SDST" | "SSRC0" | "SSRC1")) = operand.field else {
            continue;
        };
        let reg = i.field(field)?;
        let pair = operand.bits == 64;
        if reg < 128 && (reg > 107 || pair && !reg.is_multiple_of(2)) {
            return None;
        }
        if field == "SDST" && !cmp {
            writes = (if pair { 3u128 } else { 1 }) << reg;
            if !old {
                continue;
            }
        }
        reads.push(reg);
        if pair && reg < 128 {
            reads.push(reg + 1);
        }
    }
    Some(Data {
        reads,
        writes,
        needs_scc,
        sets_scc,
    })
}
