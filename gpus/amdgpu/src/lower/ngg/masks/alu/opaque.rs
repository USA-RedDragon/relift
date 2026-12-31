//! Effect-only transfer. No numerical float result, mode, exception or
//! predicate is inferred. Only allow lane-local writes to one vector word
//! (including packed or partial writes), or a single Wave64 vote. A floating
//! CMPX cannot decide the next active set except when it was already empty.
use super::{Controls, EXEC, Inst, NggMaskProof, Proof, Value, Word, destination, pair_register};
use crate::lower::ngg::masks::active;
use crate::table::Kind;

pub(super) enum Effect {
    Lane,
    Vote,
    Exec,
}

pub(super) fn effect(name: &str) -> Option<Effect> {
    Some(match name {
        n if n.starts_with("V_CMPX_") && n.ends_with("_F32") => Effect::Exec,
        n if n.starts_with("V_CMP_") && n.ends_with("_F32") => Effect::Vote,
        "V_ADD_F32"
        | "V_SUB_F32"
        | "V_SUBREV_F32"
        | "V_MUL_F32"
        | "V_MAC_F32"
        | "V_FMAC_F32"
        | "V_FMA_F32"
        | "V_FMAAK_F32"
        | "V_FMAMK_F32"
        | "V_MAD_F32"
        | "V_MADAK_F32"
        | "V_MADMK_F32"
        | "V_FMA_MIX_F32"
        | "V_FMA_MIXLO_F16"
        | "V_FMA_MIXHI_F16"
        | "V_CEIL_F32"
        | "V_FLOOR_F32"
        | "V_RNDNE_F32"
        | "V_TRUNC_F32"
        | "V_FRACT_F32"
        | "V_EXP_F32"
        | "V_LOG_F32"
        | "V_COS_F32"
        | "V_SIN_F32"
        | "V_RCP_F32"
        | "V_RCP_IFLAG_F32"
        | "V_RSQ_F32"
        | "V_SQRT_F32"
        | "V_MIN_F32"
        | "V_MAX_F32"
        | "V_MIN_F16"
        | "V_MAX_F16"
        | "V_MIN3_F32"
        | "V_MAX3_F32"
        | "V_MED3_F32"
        | "V_CVT_F16_F32"
        | "V_CVT_F32_F16"
        | "V_CVT_F32_U32"
        | "V_CVT_F32_I32"
        | "V_CVT_I32_F32"
        | "V_CVT_U32_F32"
        | "V_CVT_F32_UBYTE0"
        | "V_CVT_F32_UBYTE1"
        | "V_CVT_F32_UBYTE2"
        | "V_CVT_F32_UBYTE3"
        | "V_CVT_PKRTZ_F16_F32" => Effect::Lane,
        _ => return None,
    })
}

impl NggMaskProof {
    pub(super) fn invalidate(
        &mut self,
        i: &Inst,
        controls: &Controls,
        effect: Effect,
    ) -> Proof<()> {
        let (a, b) = controls.regs(i, (128, 128));
        for op in i.op().operands.iter().filter(|op| op.input) {
            let code = match op.field {
                Some("VSRC0") => a,
                Some("VSRC1") if i.encoding().name.contains("SDWA") => b,
                Some("VSRC1") => 256 + i.field("VSRC1").ok_or("NGG float VGPR")? as usize,
                Some(field @ ("SRC0" | "SRC1" | "SRC2")) => {
                    i.field(field).ok_or("NGG float operand")? as usize
                }
                Some("LITERAL") => continue,
                _ => return Err("NGG float source effect"),
            };
            if op.bits > 32 {
                return Err("NGG wide float operand");
            }
            for lane in active(self.exec()) {
                self.operand(i, code, lane)?;
            }
        }
        match effect {
            Effect::Exec if self.exec() != 0 => Err("NGG unknown float EXEC"),
            Effect::Exec => Ok(()),
            Effect::Vote => {
                let d = i
                    .field("VDST")
                    .map_or_else(|| destination(i), |v| v as usize);
                if !pair_register(d) || d == EXEC {
                    return Err("NGG float mask destination");
                }
                let half = |bits: u32| {
                    if bits == 0 {
                        Word::Known(0)
                    } else {
                        Word::Unknown
                    }
                };
                self.publish(
                    d,
                    true,
                    Value(half(self.exec() as u32), half((self.exec() >> 32) as u32)),
                )
            }
            Effect::Lane => {
                let mut out = i.op().operands.iter().filter(|op| op.output);
                let dst = out.next().ok_or("NGG float result")?;
                if out.next().is_some()
                    || dst.field != Some("VDST")
                    || dst.kind != Kind::Vgpr
                    || dst.bits > 32
                {
                    return Err("NGG float result effect");
                }
                let d = i.field("VDST").ok_or("NGG float destination")? as usize;
                for lane in active(self.exec()) {
                    if matches!(i.name(), "V_MAC_F32" | "V_FMAC_F32") || dst.bits < 32 {
                        self.vector[d][lane].data()?;
                    }
                    self.vector[d][lane] = controls.output(Word::Unknown, self.vector[d][lane])?;
                }
                Ok(())
            }
        }
    }
}
