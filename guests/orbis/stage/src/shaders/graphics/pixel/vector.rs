use super::{Inst, State, Value};

impl State {
    pub(super) fn vector(&mut self, i: &Inst) -> Result<(), String> {
        let [w, z, ..] = i.raw;
        let (dst, args, literal) = match i.encoding().name {
            "ENC_VOP1" | "VOP1_INST_LITERAL" => {
                ((w >> 17) & 255, [w & 511, 128, 128], i.words() == 2)
            }
            "ENC_VOP2" | "VOP2_INST_LITERAL" => (
                (w >> 17) & 255,
                [w & 511, 256 + ((w >> 9) & 255), 128],
                i.words() == 2,
            ),
            "ENC_VOP3" | "VOP3_INST_LITERAL" => (
                w & 255,
                [z & 511, (z >> 9) & 511, (z >> 18) & 511],
                i.words() == 3,
            ),
            _ => {
                return Err(format!(
                    "pixel vector encoding {} {}",
                    i.name(),
                    i.encoding().name
                ));
            }
        };
        let n = match i.name() {
            "V_MOV_B32" | "V_CVT_U32_F32" | "V_RCP_F32" | "V_RSQ_F32" => 1,
            "V_ADD_F32" | "V_SUB_F32" | "V_MUL_F32" | "V_MAC_F32" | "V_MIN_F32" | "V_MAX_F32"
            | "V_LSHLREV_B32" => 2,
            "V_AND_OR_B32" | "V_LSHL_OR_B32" | "V_MAD_F32" | "V_FMA_F32" => 3,
            name => return Err(format!("pixel vector unsupported {name}")),
        };
        for &src in &args[..n] {
            if src >= 256 {
                self.require(src - 256)?;
            } else if !matches!(src, 240..=248)
                && (!self.scalar(src, false) || src == 255 && !literal)
            {
                return Err("pixel vector unavailable scalar".into());
            }
        }
        if i.name() == "V_MAC_F32" {
            self.require(dst)?;
        }
        if self.values[dst as usize] == Value::Pending {
            return Err("pixel vector overwrites pending sample".into());
        }
        self.values[dst as usize] = Value::Ready;
        Ok(())
    }
}
