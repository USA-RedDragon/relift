use super::{Arg, EXEC_LO, Inst, Res, SIGN, Subword, Tx, unsupported};
use relift_gpu_nv::spirv::{glsl, op};

/// RDNA 2 §§12.8 (VOP1 11), 6.2.5: compact expansion reads low FP16;
/// VOP3 uses OP_SEL[0]. MODE 0xc0 preserves FP16 input denormals.
pub(in crate::lower) fn compact_expand(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL")
        && i.op().opcode == 11
}

pub(in crate::lower) fn accepts(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        && matches!(
            i.op().opcode,
            0x18a | 0x18b | 0x1d0..=0x1d3 | 0x1e3 | 0x1e4 | 0x312 | 0x313
        )
}

impl Tx {
    pub(in crate::lower::valu) fn expand_half(&mut self, word: u32) -> u32 {
        let a = self.half_parts(word);
        let sign = self.opk(op::SHIFT_LEFT_LOGICAL, a.sign, 16);
        let fraction = self.opk(op::BITWISE_AND, a.mag, 1023);
        let fraction32 = self.opk(op::SHIFT_LEFT_LOGICAL, fraction, 13);
        let high = self.opk(op::SHIFT_LEFT_LOGICAL, a.mag, 13);
        let normal = self.opk(op::I_ADD, high, 112 << 23);
        let top = self.clz(fraction);
        let shift = self.opk(op::I_SUB, top, 8);
        let shift = self.opk(op::BITWISE_AND, shift, 31);
        let frac = self.op(op::SHIFT_LEFT_LOGICAL, fraction, shift);
        let frac = self.opk(op::BITWISE_AND, frac, 0x7f_ffff);
        let bias = self.cu(134);
        let exp = self.op(op::I_SUB, bias, top);
        let exp = self.opk(op::SHIFT_LEFT_LOGICAL, exp, 23);
        let subnormal = self.op(op::BITWISE_OR, frac, exp);
        let zero = self.testk(op::I_EQUAL, fraction, 0);
        let subnormal = self.selk_keep(zero, 0, subnormal);
        let small = self.testk(op::U_LESS_THAN, a.mag, 1024);
        let finite = self.sel(small, subnormal, normal);
        let special = self.opk(op::BITWISE_OR, fraction32, 0x7f80_0000);
        let special = if self.ieee {
            let quiet = self.selk(a.nan, 0x40_0000, 0);
            self.op(op::BITWISE_OR, special, quiet)
        } else {
            special
        };
        let not_finite = self.or_b(a.inf, a.nan);
        let value = self.sel(not_finite, special, finite);
        self.op(op::BITWISE_OR, value, sign)
    }

    pub(in crate::lower::valu) fn narrow_half(&mut self, bits: u32) -> u32 {
        let sign = self.opk(op::SHIFT_RIGHT_LOGICAL, bits, 16);
        let sign = self.opk(op::BITWISE_AND, sign, SIGN);
        let mut mag = self.opk(op::BITWISE_AND, bits, 0x7fff_ffff);
        if self.half_mode & 0x10 == 0 {
            let tiny = self.testk(op::U_LESS_THAN, mag, 0x80_0000);
            mag = self.selk_keep(tiny, 0, mag);
        }
        let e = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let frac = self.opk(op::BITWISE_AND, mag, 0x7f_ffff);
        let normal = self.testk(op::U_GREATER_THAN_EQUAL, e, 113);
        let normal_input = self.nz(e);
        let hidden = self.selk(normal_input, 0x80_0000, 0);
        let significand = self.op(op::BITWISE_OR, frac, hidden);
        let pivot = self.cu(126);
        let subshift = self.op(op::I_SUB, pivot, e);
        let limit = self.cu(31);
        let subshift = self.ext(self.u32t, glsl::U_MIN, &[subshift, limit]);
        let normal_shift = self.cu(13);
        let shift = self.sel(normal, normal_shift, subshift);
        let q = self.op(op::SHIFT_RIGHT_LOGICAL, significand, shift);
        let kept = self.op(op::SHIFT_LEFT_LOGICAL, q, shift);
        let rem = self.op(op::I_SUB, significand, kept);
        let neg = self.nz(sign);
        let mode = self.half_mode >> 2 & 3;
        let increment = match mode {
            0 => {
                let halfshift = self.opk(op::I_SUB, shift, 1);
                let one = self.cu(1);
                let midpoint = self.op(op::SHIFT_LEFT_LOGICAL, one, halfshift);
                let above = self.test(op::U_GREATER_THAN, rem, midpoint);
                let tie = self.test(op::I_EQUAL, rem, midpoint);
                let odd = self.opk(op::BITWISE_AND, q, 1);
                let odd = self.nz(odd);
                let round_tie = self.and_b(tie, odd);
                let up = self.or_b(above, round_tie);
                self.selk(up, 1, 0)
            }
            1 | 2 => {
                let side = if mode == 1 { self.not_b(neg) } else { neg };
                let lost = self.nz(rem);
                let up = self.and_b(side, lost);
                self.selk(up, 1, 0)
            }
            _ => self.cu(0),
        };
        let raised = self.op(op::I_ADD, q, increment);
        let offset = self.opk(op::I_SUB, e, 113);
        let offset = self.opk(op::SHIFT_LEFT_LOGICAL, offset, 10);
        let normal_value = self.op(op::I_ADD, raised, offset);
        let finite = self.sel(normal, normal_value, raised);
        let overflow = self.testk(op::U_GREATER_THAN_EQUAL, e, 143);
        let limit = match mode {
            0 => self.cu(0x7c00),
            1 => self.selk(neg, 0x7bff, 0x7c00),
            2 => self.selk(neg, 0x7c00, 0x7bff),
            _ => self.cu(0x7bff),
        };
        let mut finite = self.sel(overflow, limit, finite);
        if self.half_mode & 0x80 == 0 {
            let first_normal = match mode {
                0 => self.cu(0x387f_f000),
                1 => self.selk(neg, 0x3880_0000, 0x387f_e001),
                2 => self.selk(neg, 0x387f_e001, 0x3880_0000),
                _ => self.cu(0x3880_0000),
            };
            let tiny = self.test(op::U_LESS_THAN, mag, first_normal);
            finite = self.selk_keep(tiny, 0, finite);
        }
        let payload = self.opk(op::SHIFT_RIGHT_LOGICAL, frac, 13);
        let nan = self.opk(op::BITWISE_OR, payload, 0x7e00);
        let nonzero = self.nz(frac);
        let inf = self.cu(0x7c00);
        let special = self.sel(nonzero, nan, inf);
        let nonfinite = self.testk(op::I_EQUAL, e, 255);
        let result = self.sel(nonfinite, special, finite);
        self.op(op::BITWISE_OR, sign, result)
    }

    fn half_to_int16(&mut self, word: u32, signed: bool) -> u32 {
        let a = self.half_parts(word);
        let exp = self.opk(op::SHIFT_RIGHT_LOGICAL, a.mag, 10);
        let mant = self.opk(op::BITWISE_AND, a.mag, 1023);
        let mant = self.opk(op::BITWISE_OR, mant, 1024);
        let pivot = self.cu(25);
        let clamped_hi = self.ext(self.u32t, glsl::U_MAX, &[exp, pivot]);
        let clamped_lo = self.ext(self.u32t, glsl::U_MIN, &[exp, pivot]);
        let left = self.opk(op::I_SUB, clamped_hi, 25);
        let right = self.op(op::I_SUB, pivot, clamped_lo);
        let whole = self.op(op::SHIFT_LEFT_LOGICAL, mant, left);
        let whole = self.op(op::SHIFT_RIGHT_LOGICAL, whole, right);
        let limit = self.cu(65535);
        let n = self.ext(self.u32t, glsl::U_MIN, &[whole, limit]);
        let negative = self.nz(a.sign);
        let zero = self.cu(0);
        let value = if signed {
            let limit = self.selk(negative, 32768, 32767);
            let n = self.ext(self.u32t, glsl::U_MIN, &[n, limit]);
            let neg = self.op(op::I_SUB, zero, n);
            self.sel(negative, neg, n)
        } else {
            self.sel(negative, zero, n)
        };
        self.sel(a.nan, zero, value)
    }

    pub(in crate::lower::valu) fn convert_half(&mut self, i: &Inst) -> Res<()> {
        let get = |field| i.field(field).unwrap_or(0);
        let opcode = if compact_expand(i) {
            0x18b
        } else {
            i.op().opcode
        };
        if self.waves.is_some()
            && self.wave64
            && (matches!(opcode, 0x1d2 | 0x1d3) || opcode == 0x18b && self.wave_math.is_none())
        {
            return unsupported(i, "unverified wave64 half conversion");
        }
        let packed = opcode >= 0x312;
        let src32 = opcode == 0x18a;
        let dst32 = opcode == 0x18b || packed;
        let int_src = matches!(opcode, 0x1d0 | 0x1d1);
        let n = if packed { 2 } else { 1 };
        let sel = get("OP_SEL");
        let abs = get("ABS");
        let neg = get("NEG");
        let select_in = if src32 { 0 } else { (1 << n) - 1 };
        let select_out = if packed || !dst32 { 8 } else { 0 };
        if sel & !(select_in | select_out) != 0 || (abs | neg) >> n != 0 {
            return unsupported(i, "reserved half conversion selectors");
        }
        let scale = get("OMOD");
        let clamp = get("CLAMP") != 0;
        let float_out = matches!(opcode, 0x18a | 0x18b | 0x1d0 | 0x1d1);
        if (packed && scale != 0) || (int_src && (abs | neg) != 0) {
            return unsupported(i, "reserved half conversion modifiers");
        }
        if opcode == 0x18b && scale != 0 && self.half_mode & 0x20 == 0 {
            return unsupported(i, "unverified FP32 output-FTZ half expansion OMOD");
        }
        if clamp && float_out && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        let mut args = Vec::new();
        for (k, name) in ["SRC0", "SRC1"].into_iter().take(n).enumerate() {
            let code = self.vfield(i, name)?;
            let src = if src32 || int_src {
                self.vsrc(i, code)?
            } else {
                self.half_source(i, code)?
            };
            let index = if src32 { 6 } else { 4 + ((sel >> k) & 1) };
            args.push(Arg {
                src,
                select: Subword::new(i, index)?,
                sext: opcode == 0x1d1,
                abs: false,
                neg: false,
            });
        }
        let dst = self.vfield(i, "VDST")?;
        let target = Subword::new(i, if dst32 { 6 } else { 4 + (sel >> 3) })?;
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let mut values = [0; 2];
            for (k, arg) in args.iter().enumerate() {
                let bits = t.arg(*arg, lane);
                let shift = if src32 { 31 } else { 15 };
                let bits = t.opk(op::BITWISE_AND, bits, !(((abs >> k) & 1) << shift));
                values[k] = t.opk(op::BITWISE_XOR, bits, ((neg >> k) & 1) << shift);
            }
            let a = values[0];
            let mut result = match opcode {
                0x18a => t.narrow_half(a),
                0x18b => t.expand_half(a),
                0x1d0 | 0x1d1 => {
                    let zero = t.cu(0);
                    let neg = t.testk(op::S_LESS_THAN, a, 0);
                    let opposite = t.op(op::I_SUB, zero, a);
                    let mag = t.sel(neg, opposite, a);
                    let leading = t.clz(mag);
                    let shift = t.opk(op::I_SUB, leading, 8);
                    let shift = t.opk(op::BITWISE_AND, shift, 31);
                    let frac = t.op(op::SHIFT_LEFT_LOGICAL, mag, shift);
                    let frac = t.opk(op::BITWISE_AND, frac, 0x7f_ffff);
                    let bias = t.cu(158);
                    let exp = t.op(op::I_SUB, bias, leading);
                    let exp = t.opk(op::SHIFT_LEFT_LOGICAL, exp, 23);
                    let value = t.op(op::BITWISE_OR, exp, frac);
                    let sign = t.selk(neg, 0x8000_0000, 0);
                    let value = t.op(op::BITWISE_OR, value, sign);
                    let nonzero = t.nz(a);
                    let bits = t.sel(nonzero, value, zero);
                    t.narrow_half(bits)
                }
                0x1d2 | 0x1d3 => t.half_to_int16(a, opcode == 0x1d3),
                _ => {
                    let signed = matches!(opcode, 0x1e3 | 0x312);
                    let a = t.expand_half(a);
                    let lo = t.norm16(a, signed);
                    if packed && sel & 8 != 0 {
                        t.opk(op::SHIFT_LEFT_LOGICAL, lo, 16)
                    } else if packed {
                        let b = t.expand_half(values[1]);
                        let hi = t.norm16(b, signed);
                        let hi = t.opk(op::SHIFT_LEFT_LOGICAL, hi, 16);
                        t.op(op::BITWISE_OR, lo, hi)
                    } else {
                        lo
                    }
                }
            };
            if float_out && !dst32 {
                result = t.half_output(result, scale, clamp);
            } else if float_out && clamp {
                let zero = t.cu(0);
                let one = t.cu(0x3f80_0000);
                let mag = t.opk(op::BITWISE_AND, result, 0x7fff_ffff);
                let upper = t.ext(t.u32t, glsl::U_MIN, &[mag, one]);
                let neg = t.testk(op::U_GREATER_THAN, result, 0x7fff_ffff);
                let clipped = t.sel(neg, zero, upper);
                let nan = t.testk(op::U_GREATER_THAN, mag, 0x7f80_0000);
                let on_nan = if t.dx10_clamp == Some(true) {
                    zero
                } else {
                    result
                };
                result = t.sel(nan, on_nan, clipped);
            }
            target.store(t, dst, lane, result, if dst32 { 4 } else { 2 });
            Ok(())
        })
    }
}
