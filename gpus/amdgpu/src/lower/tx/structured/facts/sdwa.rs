use super::{Facts, Inst, Options, Res, stop};

impl Facts {
    fn sdwa_source(&self, code: u32, control: u32) -> Res<()> {
        if control & 128 == 0 {
            self.source(256 + code)
        } else if matches!(code, 0..=105 | 128..=208 | 240..=248) {
            self.source(code)
        } else {
            Err(stop("SDWA scalar source"))
        }
    }

    pub(super) fn sdwa(&mut self, i: &Inst, options: &Options) -> Res<()> {
        let [w, b, ..] = i.raw;
        let name = i.name();
        let dst = (w >> 17 & 255) as usize;
        let source = b & 255;
        let second = w >> 9 & 255;
        if options.combined_sampler && crate::lower::valu::sampled_sdwa::unary(i) {
            let src = crate::lower::valu::sampled_sdwa::source(i)?;
            if src >= 256 && i.op().opcode == 11 {
                let v = (src - 256) as usize;
                self.vm.check(v)?;
                if !self.vector[v] && self.halves[v] & (1 << (b >> 16 & 1)) == 0 {
                    return Err(stop("undefined SDWA half"));
                }
            } else {
                self.source(src)?;
            }
            return self.write_vector(dst, options);
        }
        if i.encoding().name == "VOP1_VOP_SDWA" && name == "V_MOV_B32" {
            let sel = b >> 8 & 7;
            let unused = b >> 11 & 3;
            if b & 0xff70_e000 != 0 || b >> 16 & 7 == 7 || sel == 7 || unused == 3 {
                return Err(stop("SDWA modifiers"));
            }
            self.sdwa_source(source, b >> 16)?;
            if sel != 6 && unused == 2 && !self.vector[dst] {
                return Err(stop("undefined SDWA preserve"));
            }
            return self.write_vector(dst, options);
        }
        if b & 0x4f4f_0000 != 0x0606_0000 {
            return Err(stop("SDWA modifiers"));
        }
        self.sdwa_source(source, b >> 16)?;
        self.sdwa_source(second, b >> 24)?;
        match (i.encoding().name, name) {
            (
                "VOPC_VOP_SDWA_SDST_ENC",
                "V_CMP_LT_F32" | "V_CMP_GT_F32" | "V_CMP_LE_F32" | "V_CMP_GE_F32" | "V_CMP_EQ_F32"
                | "V_CMP_NEQ_F32" | "V_CMP_CLASS_F32",
            ) => {
                if !matches!(b >> 8 & 255, 0 | 234)
                    || name == "V_CMP_CLASS_F32" && b & 0x3000_0000 != 0
                {
                    return Err(stop("SDWA compare mask or modifiers"));
                }
                self.masks |= 1 << 106;
                self.coverage &= !(1 << 106);
            }
            (
                "VOP2_VOP_SDWA",
                "V_ADD_F32" | "V_SUB_F32" | "V_SUBREV_F32" | "V_MUL_F32" | "V_MIN_F32"
                | "V_MAX_F32" | "V_CNDMASK_B32",
            ) => {
                if b & 0xff00 != 0x0600
                    && !(options.dx10_clamp.is_some() && crate::lower::ps5_pixel_sdwa_clamp(i))
                {
                    return Err(stop("SDWA modifiers"));
                }
                if name == "V_CNDMASK_B32" && self.masks & (1 << 106) == 0 {
                    return Err(stop("undefined VCC"));
                }
                self.write_vector(dst, options)?;
            }
            _ => return Err(stop(&format!("unproved SDWA operation {name}"))),
        }
        Ok(())
    }
}
