use super::{Inst, Res, Tx, glsl, op, unsupported};
use crate::{Isa, lower::Stage};

impl Tx {
    pub(super) fn check_fract(&self, i: &Inst) -> Res<()> {
        if self.wave_math.is_some() && !self.wave_result_mode(i) {
            return unsupported(i, "FRACT requires Wave64 c0 IEEE off DX10 on");
        }
        if i.isa != Isa::Ps5 || self.stage != Stage::Pixel && self.wave_math.is_none() {
            return unsupported(i, "PS5 pixel only");
        }
        match i.encoding().name {
            "ENC_VOP1" | "VOP1_INST_LITERAL" => {}
            "ENC_VOP3" | "VOP3_INST_LITERAL" => {
                for field in ["ABS", "NEG", "OMOD", "CLAMP", "OP_SEL", "SRC1", "SRC2"] {
                    if i.field(field) != Some(0) {
                        return unsupported(i, field);
                    }
                }
            }
            enc => return unsupported(i, enc),
        }
        if self.half_mode & 3 != 0 || self.input_denorm != self.output_denorm {
            return unsupported(i, "MODE requires FP32 RNE and matching denormal controls");
        }
        Ok(())
    }

    pub(super) fn fract_f32(&mut self, bits: u32) -> u32 {
        let zero = self.cu(0);
        let cap = self.cu(0x3f7f_ffff);
        let magnitude = self.opk(op::BITWISE_AND, bits, 0x7fff_ffff);
        let tiny = self.testk(op::U_LESS_THAN, magnitude, 0x0080_0000);
        let special = self.testk(op::U_GREATER_THAN_EQUAL, magnitude, 0x7f80_0000);
        let exceptional = self.or_b(tiny, special);
        let normal = self.sel(exceptional, zero, bits);
        let floor = self.fext(glsl::FLOOR, normal);
        let fraction = self.farith(op::F_SUB, normal, floor);
        let rounded_up = self.testk(op::I_EQUAL, fraction, 0x3f80_0000);
        let bounded = self.sel(rounded_up, cap, fraction);
        let small = if self.input_denorm {
            let negative_nonzero = self.testk(op::U_GREATER_THAN, bits, 0x8000_0000);
            self.sel(negative_nonzero, cap, magnitude)
        } else {
            zero
        };
        let finite = self.sel(tiny, small, bounded);
        let infinity = self.testk(op::I_EQUAL, magnitude, 0x7f80_0000);
        let indefinite = self.cu(0xffc0_0000);
        let nonfinite = self.sel(infinity, indefinite, bits);
        self.sel(special, nonfinite, finite)
    }
}
