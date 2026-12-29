//! RDNA 2 §4.6 and §12: EXECZ may skip an empty set of vector writes.
//! A literal move inside the skip is private only until the join. A later
//! read needs a fresh definition, even when the current lane was active.

use super::{Inst, VCC_LO, reads_mask};

pub(super) fn prove(p: &[Inst]) -> Option<()> {
    let (last, mut rest) = p.split_last()?;
    (last.name() == "S_ENDPGM" && p.iter().all(|i| i.isa == crate::Isa::Ps5)).then_some(())?;
    let mut stale = 0u128;
    let mut saved = false;
    let mut curves = 0;
    while let Some((i, tail)) = rest.split_first() {
        rest = tail;
        match i.name() {
            "S_MOV_B64" if !saved && i.raw[0] == 0xbeea047e => saved = true,
            "S_MOV_B32" if i.encoding().name == "SOP1_INST_LITERAL" => {
                let dst = i.field("SDST")?;
                (dst < VCC_LO).then_some(())?;
                stale &= !(1 << dst);
            }
            "V_MUL_F32" | "V_CVT_PKRTZ_F16_F32"
                if matches!(i.encoding().name, "ENC_VOP2" | "VOP2_INST_LITERAL") =>
            {
                let src = i.field("SRC0")?;
                (matches!(src,0..=105|255..=511) && !reads_mask(i, stale, false)).then_some(())?;
            }
            "EXP" if rest.is_empty() && i.raw[0] == 0xf8001c0f => (),
            "V_CMPX_NLE_F32" if saved && i.encoding().name == "VOPC_VOP_SDWA_SDST_ENC" => {
                (i.raw[1] & 0x7f7fff00 == 0x06060000).then_some(())?;
                for (select, reg) in [("S0", "VSRC0"), ("S1", "VSRC1")] {
                    if i.field(select)? != 0 {
                        let s = i.field(reg)?;
                        (s < VCC_LO && stale & (1 << s) == 0).then_some(())?;
                    }
                }
                let (branch, body) = rest.split_first()?;
                (branch.name() == "S_CBRANCH_EXECZ").then_some(())?;
                let (ops, join) = body.split_at_checked(5)?;
                let (restore, next) = join.split_first()?;
                (branch.field("SIMM16")? as usize == ops.iter().map(Inst::words).sum::<usize>()
                    && restore.raw[0] == 0xbefe046a)
                    .then_some(())?;
                let mut local = None;
                let mut expected =
                    ["V_LOG_F32", "V_MUL_F32", "V_EXP_F32", "V_MADAK_F32"].into_iter();
                for op in ops {
                    if op.name() == "S_MOV_B32" && op.encoding().name == "SOP1_INST_LITERAL" {
                        let dst = op.field("SDST")?;
                        (local.is_none() && dst < VCC_LO).then_some(())?;
                        local = Some(dst);
                        continue;
                    }
                    (op.name() == expected.next()?).then_some(())?;
                    let src = op.field("SRC0")?;
                    match (op.name(), op.encoding().name) {
                        ("V_LOG_F32" | "V_EXP_F32", "ENC_VOP1") if src >= 256 => (),
                        ("V_MUL_F32", "VOP2_INST_LITERAL") if src == 255 => (),
                        ("V_MADAK_F32", "VOP2_INST_LITERAL") if src == local? => (),
                        _ => return None,
                    }
                }
                stale |= 1 << local?;
                curves += 1;
                rest = next;
            }
            _ => return None,
        }
    }
    (curves > 0).then_some(())
}
