use super::{Inst, State, Value};

impl State {
    pub(super) fn vector(&mut self, i: &Inst, vcc: &mut bool) -> Result<(), String> {
        let [w, z, ..] = i.raw;
        let compare = matches!(i.name(), "V_CMP_LT_F32" | "V_CMP_LE_F32");
        if compare && i.encoding().name != "ENC_VOPC" {
            return Err(format!(
                "pixel compare encoding {} {}",
                i.name(),
                i.encoding().name
            ));
        }
        if i.name() == "V_CNDMASK_B32"
            && (!*vcc || !matches!(i.encoding().name, "ENC_VOP2" | "VOP2_VOP_SDWA"))
        {
            return Err("pixel V_CNDMASK_B32 requires VOP2 or DWORD SDWA and defined VCC".into());
        }
        if i.name() == "V_MADAK_F32" && (i.encoding().name != "VOP2_INST_LITERAL" || w & 511 == 255)
        {
            return Err("pixel V_MADAK_F32 requires one literal addend".into());
        }
        let (dst, args, literal) = match i.encoding().name {
            "ENC_VOP1" | "VOP1_INST_LITERAL" => {
                ((w >> 17) & 255, [w & 511, 128, 128], i.words() == 2)
            }
            "ENC_VOP2" | "VOP2_INST_LITERAL" | "ENC_VOPC" => (
                (w >> 17) & 255,
                [w & 511, 256 + ((w >> 9) & 255), 128],
                i.words() == 2,
            ),
            "VOP2_VOP_SDWA"
                if matches!(
                    i.name(),
                    "V_MUL_F32" | "V_MAX_F32" | "V_ADD_F32" | "V_CNDMASK_B32"
                ) =>
            {
                let supported = if i.name() == "V_CNDMASK_B32" {
                    matches!(z >> 8, 0x061606 | 0x868606)
                } else {
                    z & 0x4f4f_ff00 == 0x0606_0600
                        || relift_gpu_amdgpu::lower::ps5_pixel_sdwa_clamp(i)
                };
                if !supported {
                    return Err(format!(
                        "pixel SDWA {} dst={} src0={} src1={}",
                        i.name(),
                        z >> 8 & 255,
                        z >> 16 & 127,
                        z >> 24 & 127
                    ));
                }
                let a = (z & 255) + if z & (1 << 23) == 0 { 256 } else { 0 };
                let b = ((w >> 9) & 255) + if z & (1 << 31) == 0 { 256 } else { 0 };
                ((w >> 17) & 255, [a, b, 128], false)
            }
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
            | "V_LSHLREV_B32" | "V_CMP_LT_F32" | "V_CMP_LE_F32" | "V_CNDMASK_B32"
            | "V_MADAK_F32" => 2,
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
        if compare {
            self.scalars &= !(3 << 106);
            *vcc = true;
            return Ok(());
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
