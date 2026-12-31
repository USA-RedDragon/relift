//! Checked Wave64 FP32 output controls. RDNA 2 §§6.2.1–2, 6.8, 12.7–8,
//! 12.12, 12.19.2. MAC and MAD use the earlier RDNA operand definitions.

use super::{Arg, EXEC_LO, Inst, Res, Subword, Tx, op, unsupported};

/// Explicit source count, not instruction length. The two accumulates also
/// read VDST, which is never affected by the multiplicands' ABS or NEG.
const FORMS: &[(&str, usize)] = &[
    ("V_FRACT_F32", 1),
    ("V_RCP_F32", 1),
    ("V_LOG_F32", 1),
    ("V_EXP_F32", 1),
    ("V_SQRT_F32", 1),
    ("V_ADD_F32", 2),
    ("V_SUB_F32", 2),
    ("V_SUBREV_F32", 2),
    ("V_MUL_F32", 2),
    ("V_MIN_F32", 2),
    ("V_MAX_F32", 2),
    ("V_MAC_F32", 2),
    ("V_FMAC_F32", 2),
    ("V_MAD_F32", 3),
    ("V_FMA_F32", 3),
    ("V_MIN3_F32", 3),
    ("V_MAX3_F32", 3),
    ("V_MED3_F32", 3),
];

/// The checked emitter stops before publishing a payload where native
/// all-NaN selection differs from the ordinary Vulkan arithmetic path.
pub(in crate::lower) fn scaled_payload(i: &Inst) -> bool {
    i.field("CLAMP") == Some(0)
        && i.field("OMOD").is_some_and(|m| m != 0)
        && FORMS.iter().any(|&(name, n)| n >= 2 && name == i.name())
}

impl Tx {
    /// RDNA 2 §12.8, opcodes 14, 63 and 64. After input flush, zeros
    /// retain their sign and exponent zero. Specials pass through MANT.
    pub(super) fn wave_decompose(&mut self, i: &Inst, value: u32) -> Option<u32> {
        match i.name() {
            "V_CVT_OFF_F32_I4" => {
                let nibble = Subword { shift: 0, width: 4 }.extract(self, value, true);
                let integer = self.i2f(nibble, true);
                let scale = self.cu(0x3d80_0000);
                return Some(self.farith(op::F_MUL, integer, scale));
            }
            "V_FREXP_EXP_I32_F32" | "V_FREXP_MANT_F32" => {}
            _ => return None,
        }
        let input = self.flush_bits(value);
        let exp = self.opk(op::BITWISE_AND, input, 0x7f80_0000);
        let zero = self.testk(op::I_EQUAL, exp, 0);
        let special = self.testk(op::I_EQUAL, exp, 0x7f80_0000);
        let exceptional = self.or_b(zero, special);
        Some(if i.name() == "V_FREXP_EXP_I32_F32" {
            let bits = self.opk(op::SHIFT_RIGHT_LOGICAL, exp, 23);
            let exponent = self.opk(op::I_SUB, bits, 126);
            self.selk_keep(exceptional, 0, exponent)
        } else {
            let bits = self.opk(op::BITWISE_AND, input, 0x807f_ffff);
            let mantissa = self.opk(op::BITWISE_OR, bits, 0x3f00_0000);
            self.sel(exceptional, input, mantissa)
        })
    }

    pub(super) fn wave_output(&mut self, i: &Inst) -> Option<Res<()>> {
        let enc = i.encoding().name;
        let sdwa = matches!(enc, "VOP1_VOP_SDWA" | "VOP2_VOP_SDWA");
        if !self.wave_result_mode(i) || !sdwa && !matches!(enc, "ENC_VOP3" | "VOP3_INST_LITERAL") {
            return None;
        }
        let scale = i.field("OMOD")?;
        let clamp = i.field("CLAMP")? != 0;
        let (_, count) = *FORMS.iter().find(|(name, _)| *name == i.name())?;
        if !clamp && scale == 0 && (count != 1 || i.name() == "V_SQRT_F32") {
            return None;
        }
        if i.name() == "V_FMAC_F32" {
            return Some(unsupported(
                i,
                "FMAC clamp or scale needs a fused FTZ proof",
            ));
        }
        if count == 3 && clamp {
            return None;
        }
        if sdwa && matches!(i.name(), "V_MAC_F32" | "V_MUL_F32") {
            return None;
        }
        Some(self.wave_modified(i, count, sdwa, scale, clamp))
    }

    /// RDNA 2 §6.2 allows two uniform values for binary VALU without an
    /// implicit scalar input. Table 88 selects SGPRs independently.
    fn wave_modified(
        &mut self,
        i: &Inst,
        count: usize,
        sdwa: bool,
        scale: u32,
        clamp: bool,
    ) -> Res<()> {
        let dst = self.vfield(i, "VDST")?;
        let mut args = Vec::with_capacity(count);
        if sdwa {
            let bits = i.raw[1];
            let (mask, expected) = if count == 1 {
                (0xff4f_1f00, 0x0006_0600)
            } else {
                (0x4f4f_1f00, 0x0606_0600)
            };
            if bits & mask != expected {
                return unsupported(i, "SDWA requires full DWORDs, no SEXT or padding");
            }
            let pair = bits >> 8 == 0x0086_8626
                && matches!(i.name(), "V_MAX_F32" | "V_SUB_F32" | "V_SUBREV_F32")
                && self.wave_forms;
            if bits & 0x8080_0000 == 0x8080_0000 && !pair {
                return unsupported(i, "SDWA two scalar sources");
            }
            for (slot, field) in ["VSRC0", "VSRC1"].into_iter().take(count).enumerate() {
                let controls = bits >> (16 + 8 * slot);
                let code = self.vfield(i, field)?;
                let src = if controls & 128 == 0 {
                    code + 256
                } else if matches!(code, 0..=107 | 128..=208 | 240..=248) {
                    code
                } else {
                    return unsupported(i, "SDWA scalar source");
                };
                args.push(Arg {
                    src: self.vsrc(i, src)?,
                    select: Subword::new(i, 6)?,
                    sext: false,
                    abs: controls & 32 != 0,
                    neg: controls & 16 != 0,
                });
            }
        } else {
            for (field, limit) in [("OP_SEL", 1), ("ABS", 1 << count), ("NEG", 1 << count)] {
                if self.vfield(i, field)? >= limit {
                    return unsupported(i, field);
                }
            }
            for (slot, field) in ["SRC0", "SRC1", "SRC2"].into_iter().enumerate() {
                let code = self.vfield(i, field)?;
                if slot >= count {
                    if !matches!(code, 0 | 128) {
                        return unsupported(i, field);
                    }
                    continue;
                }
                args.push(Arg {
                    src: self.vsrc(i, code)?,
                    select: Subword::new(i, 6)?,
                    sext: false,
                    abs: self.vfield(i, "ABS")? & (1 << slot) != 0,
                    neg: self.vfield(i, "NEG")? & (1 << slot) != 0,
                });
            }
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let mut x: Vec<_> = args.iter().map(|&arg| t.arg(arg, lane)).collect();
            let mut d = if i.name() == "V_MAC_F32" {
                t.vreg(dst, lane)
            } else {
                t.cu(0)
            };
            let flush = matches!(
                i.name(),
                "V_ADD_F32" | "V_SUB_F32" | "V_SUBREV_F32" | "V_FMA_F32"
            );
            if flush {
                for arg in &mut x {
                    *arg = t.flush_bits(*arg);
                }
                d = t.flush_bits(d);
            }
            let mut value = match i.name() {
                "V_SQRT_F32" => t.sampled_sqrt_bits(x[0]),
                "V_LOG_F32" => t.ps5_log(x[0]),
                "V_EXP_F32" => t.ps5_exp(x[0]),
                "V_RCP_F32" => t.ps5_rcp(x[0]),
                "V_MUL_F32" => t.wave_product(x[0], x[1]),
                _ => t.vvalue(i, &x, lane, d, d)?,
            };
            if flush {
                value = t.flush_bits(value);
            }
            if scale != 0 {
                value = t.sampled_scale(value, scale);
            }
            if clamp {
                value = t.unit_clamp(value, true);
            }
            t.set_vreg(dst, lane, value);
            Ok(())
        })
    }
}
