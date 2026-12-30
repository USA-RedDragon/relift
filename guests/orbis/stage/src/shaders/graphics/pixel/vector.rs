use super::{Inst, State, Value};

impl State {
    pub(super) fn vector_scalar(&self, src: u32, compare: bool) -> bool {
        matches!(src, 240..=248)
            || self.scalar(src, false)
            || src == 107 && !compare && self.scalars & (1 << 107) != 0
    }

    pub(super) fn vector(
        &mut self,
        i: &Inst,
        vcc: &mut bool,
        constant_z: bool,
    ) -> Result<(), String> {
        let [w, z, ..] = i.raw;
        let compare = matches!(i.name(), "V_CMP_LT_F32" | "V_CMP_LE_F32");
        let sdwa_compare = matches!(
            i.name(),
            "V_CMP_GE_F32" | "V_CMP_CLASS_F32" | "V_CMP_NEQ_F32"
        );
        if compare && i.encoding().name != "ENC_VOPC"
            || sdwa_compare && i.encoding().name != "VOPC_VOP_SDWA_SDST_ENC"
        {
            return Err(format!(
                "pixel compare encoding {} {}",
                i.name(),
                i.encoding().name
            ));
        }
        if i.name() == "V_CNDMASK_B32" {
            let supported = match i.encoding().name {
                "ENC_VOP2" | "VOP2_VOP_SDWA" => true,
                "VOP2_INST_LITERAL" => i.words() == 2 && w & 511 == 255,
                _ => false,
            };
            if !*vcc || !supported {
                return Err(
                    "pixel V_CNDMASK_B32 requires VOP2 or DWORD SDWA and defined VCC".into(),
                );
            }
        }
        if i.name() == "V_MADAK_F32" && (i.encoding().name != "VOP2_INST_LITERAL" || w & 511 == 255)
        {
            return Err("pixel V_MADAK_F32 requires one literal addend".into());
        }
        let encoding_error = || format!("pixel vector encoding {} {}", i.name(), i.encoding().name);
        let (dst, args, literal) = match i.encoding().name {
            "ENC_VOP1" | "VOP1_INST_LITERAL" => {
                ((w >> 17) & 255, [w & 511, 128, 128], i.words() == 2)
            }
            "ENC_VOP2" | "VOP2_INST_LITERAL" | "ENC_VOPC" => (
                (w >> 17) & 255,
                [w & 511, 256 + ((w >> 9) & 255), 128],
                i.words() == 2,
            ),
            "VOPC_VOP_SDWA_SDST_ENC" | "VOP2_VOP_SDWA" => {
                let supported = match i.name() {
                    "V_CMP_CLASS_F32" => z & 0x7f7f_ff00 == 0x0636_0000,
                    "V_CMP_GE_F32" | "V_CMP_NEQ_F32" => {
                        relift_gpu_amdgpu::lower::ps5_pixel_sdwa_vcc(i) && z & 0xff00 == 0
                    }
                    "V_SUB_F32" | "V_SUBREV_F32" => z & 0x7f7f_ff00 == 0x0606_0600,
                    "V_CNDMASK_B32" => {
                        matches!(z >> 8, 0x061606 | 0x868606) || z & 0x7f7f_ff00 == 0x2606_0600
                    }
                    "V_MUL_F32" | "V_MAX_F32" | "V_ADD_F32" => {
                        z & 0x4f4f_ff00 == 0x0606_0600
                            || relift_gpu_amdgpu::lower::ps5_pixel_sdwa_clamp(i)
                    }
                    _ => return Err(encoding_error()),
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
            _ => return Err(encoding_error()),
        };
        let n = match i.name() {
            "V_MOV_B32" | "V_CVT_U32_F32" | "V_RCP_F32" | "V_RSQ_F32" => 1,
            "V_ADD_F32" | "V_SUB_F32" | "V_MUL_F32" | "V_MAC_F32" | "V_MIN_F32" | "V_MAX_F32"
            | "V_LSHLREV_B32" | "V_CMP_LT_F32" | "V_CMP_LE_F32" | "V_CNDMASK_B32"
            | "V_CMP_GE_F32" | "V_CMP_CLASS_F32" | "V_CMP_NEQ_F32" | "V_MADAK_F32" => 2,
            "V_AND_OR_B32" | "V_LSHL_OR_B32" | "V_MAD_F32" | "V_FMA_F32" => 3,
            "V_EXP_F32" | "V_LOG_F32" if constant_z => {
                if i.encoding().name != "ENC_VOP1" {
                    return Err(encoding_error());
                }
                if args[0] < 256 {
                    return Err(format!("pixel {} requires VGPR", i.name()));
                }
                1
            }
            "V_SUBREV_F32" if constant_z => 2,
            "V_MED3_F32" if constant_z => {
                if w & 0xff00 != 0 || z >> 27 != 0 {
                    return Err("pixel median modifiers".into());
                }
                3
            }
            name => return Err(format!("pixel vector unsupported {name}")),
        };
        if sdwa_compare && args[..2].iter().any(|&r| matches!(r, 106 | 107)) {
            return Err("pixel SDWA compare aliases VCC".into());
        }
        for &src in &args[..n] {
            if src >= 256 {
                self.require(src - 256)?;
            } else if !self.vector_scalar(src, compare) || src == 255 && !literal {
                return Err("pixel vector unavailable scalar".into());
            }
        }
        if compare || sdwa_compare {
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
