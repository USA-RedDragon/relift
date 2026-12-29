//! RDNA 2 binary64 unary operations, including their VOP3 forms.
//! The integer representation keeps NaN payloads, signed zeros and
//! guest denorm handling independent of the host floating-point unit.

pub(super) mod arithmetic;
mod convert;
mod extrema;

use super::super::tx::{EXEC_LO, Res, Tx, unsupported};
use crate::Inst;
use relift_gpu_nv::spirv::op;

const SIGN: u64 = 1 << 63;
const FRACTION: u64 = (1 << 52) - 1;
const HALF: u64 = 1022 << 52;
const ONE: u64 = 1023 << 52;
const INF: u64 = 2047 << 52;

pub(in crate::lower) fn accepts(i: &Inst) -> bool {
    if arithmetic::Op::decode(i).is_some() {
        return true;
    }
    i.isa == crate::Isa::Ps5
        && matches!(
            (i.encoding().name, i.op().opcode),
            ("ENC_VOP1" | "VOP1_INST_LITERAL", 3..=4 | 15..=16 | 21..=26 | 60..=61)
                | ("ENC_VOP3" | "VOP3_INST_LITERAL", 358..=359 | 387..=388 | 399..=400 | 405..=410 | 444..=445)
        )
}

impl Tx {
    /// For [1, 2^52) one unit is bit 1075 - biased exponent. Other
    /// exponents use a zero shift, including both infinities and NaNs.
    fn integral_double(&mut self, name: &str, sign: u32, mag: u32, exp: u32) -> u32 {
        let zero = self.cu64(0);
        let one = self.cu64(ONE);
        let small = self.testk(op::U_LESS_THAN, exp, 1023);
        let top = self.cu(1075);
        let distance = self.op(op::I_SUB, top, exp);
        let valid = self.testk(op::U_LESS_THAN_EQUAL, distance, 52);
        let n = self.cu(0);
        let shift = self.sel(valid, distance, n);
        let bit = self.cu64(1);
        let step = self.op64(op::SHIFT_LEFT_LOGICAL, bit, shift);
        let mask = self.opk64(op::I_SUB, step, 1);
        let rem = self.op64(op::BITWISE_AND, mag, mask);
        let rem = self.sel64(small, mag, rem);
        let base = self.op64(op::I_SUB, mag, rem);
        if name == "V_TRUNC_F64" {
            return base;
        }
        let next = self.op64(op::I_ADD, base, step);
        if name == "V_RNDNE_F64" {
            let twice = self.opk64(op::SHIFT_LEFT_LOGICAL, rem, 1);
            let tie = self.test(op::I_EQUAL, twice, step);
            let bit = self.op64(op::BITWISE_AND, base, step);
            let odd = self.nz64(bit);
            let tie_up = self.and_b(tie, odd);
            let above = self.test(op::U_GREATER_THAN, twice, step);
            let up = self.or_b(above, tie_up);
            let rounded = self.sel64(up, next, base);
            let over_half = self.testk64(op::U_GREATER_THAN, mag, HALF);
            let tiny = self.sel64(over_half, one, zero);
            self.sel64(small, tiny, rounded)
        } else {
            let direction = if name == "V_FLOOR_F64" { SIGN } else { 0 };
            let away = self.testk64(op::I_EQUAL, sign, direction);
            let fractional = self.nz64(rem);
            let up = self.and_b(away, fractional);
            let next = self.sel64(small, one, next);
            self.sel64(up, next, base)
        }
    }

    /// A subnormal needs 1..52 left shifts to restore the hidden bit.
    /// The frexp exponent is unbiased relative to [0.5, 1), not [1, 2).
    fn split_double(&mut self, mag: u32, exp: u32, exponent: bool) -> u32 {
        let lo = self.lo(mag);
        let hi = self.hi(mag);
        let l = self.clz(lo);
        let h = self.clz(hi);
        let low = self.opk(op::I_ADD, l, 21);
        let high = self.opk(op::I_SUB, h, 11);
        let nz = self.nz(hi);
        let leading = self.sel(nz, high, low);
        let normal = self.nz(exp);
        let nonzero = self.nz64(mag);
        let finite = self.testk(op::U_LESS_THAN, exp, 2047);
        let ordinary = self.and_b(nonzero, finite);
        let zero = self.cu(0);
        if exponent {
            let regular = self.opk(op::I_SUB, exp, 1022);
            let min = self.cu((-1021i32) as u32);
            let tiny = self.op(op::I_SUB, min, leading);
            let e = self.sel(normal, regular, tiny);
            self.sel(ordinary, e, zero)
        } else {
            let shift = self.sel(normal, zero, leading);
            let bits = self.op64(op::SHIFT_LEFT_LOGICAL, mag, shift);
            let fraction = self.opk64(op::BITWISE_AND, bits, FRACTION);
            let result = self.opk64(op::BITWISE_OR, fraction, HALF);
            self.sel64(ordinary, result, mag)
        }
    }

    /// RDNA 2 §6.2.2. Only normal results need exponent adjustment:
    /// rounding yields integers and frexp yields magnitudes in [0.5, 1).
    fn modify_double(&mut self, mag: u32, sign: u32, scale: u32, clamp: bool) -> u32 {
        let zero = self.cu64(0);
        let nan = self.testk64(op::U_GREATER_THAN, mag, INF);
        let mut result = self.op64(op::BITWISE_OR, mag, sign);
        if self.ieee {
            let quiet = self.opk64(op::BITWISE_OR, result, 1 << 51);
            result = self.sel64(nan, quiet, result);
        } else if self.half_mode & 0x80 == 0 && scale != 0 {
            let delta = if scale == 3 {
                0u64.wrapping_sub(1 << 52)
            } else {
                u64::from(scale) << 52
            };
            let scaled = self.opk64(op::I_ADD, mag, delta);
            let overflow = self.testk64(op::U_GREATER_THAN_EQUAL, scaled, INF);
            let infinity = self.cu64(INF);
            let limited = self.sel64(overflow, infinity, scaled);
            let signed = self.op64(op::BITWISE_OR, sign, limited);
            let finite = self.testk64(op::U_LESS_THAN, mag, INF);
            let nonzero = self.sel64(finite, signed, result);
            let nz = self.nz64(mag);
            result = self.sel64(nz, nonzero, zero);
        }
        if clamp {
            let one = self.cu64(ONE);
            let above = self.testk64(op::U_GREATER_THAN, result, ONE);
            let upper = self.sel64(above, one, result);
            let negative = self.nz64(sign);
            let saturated = self.sel64(negative, zero, upper);
            let on_nan = if self.dx10_clamp == Some(true) {
                zero
            } else {
                result
            };
            result = self.sel64(nan, on_nan, saturated);
        }
        result
    }

    /// gfx1036 ignores OMOD and CLAMP for the integer exponent result.
    pub(super) fn unary_double(&mut self, i: &Inst) -> Res<()> {
        let get = |name| i.field(name).unwrap_or(0);
        let exponent = i.name() == "V_FREXP_EXP_I32_F64";
        let integer = matches!(i.name(), "V_CVT_I32_F64" | "V_CVT_U32_F64");
        let single = i.name() == "V_CVT_F32_F64";
        let widen = i.name().starts_with("V_CVT_F64_");
        let scale = get("OMOD");
        let clamp = get("CLAMP") != 0;
        let abs = get("ABS");
        let neg = get("NEG");
        if abs | neg > 1 || get("OP_SEL") != 0 {
            return unsupported(i, "reserved FP64 modifiers");
        }
        if !exponent && !integer && clamp && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        let dst = self.vfield(i, "VDST")?;
        let src = self.vfield(i, "SRC0")?;
        if (dst == 255 && !(exponent || integer || single)) || (src == 511 && !widen) {
            return unsupported(i, "VGPR pair crosses register file");
        }
        let uniform = match src {
            256.. => None,
            _ if widen => Some(self.scode32(i, src)?),
            255 => {
                let literal = self.vfield(i, "LITERAL")?;
                Some(self.cu64(u64::from(literal) << 32))
            }
            _ => Some(self.scode64(i, src, false)?),
        };
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let value = uniform.unwrap_or_else(|| {
                let lo = t.vreg(src - 256, lane);
                if widen {
                    return lo;
                }
                let hi = t.vreg(src - 255, lane);
                t.pair(lo, hi)
            });
            if widen {
                let mag = t.opk(op::BITWISE_AND, value, !(abs << 31));
                let word = t.opk(op::BITWISE_XOR, mag, neg << 31);
                let (mag, sign) = if i.name() == "V_CVT_F64_F32" {
                    t.widen_float(word)
                } else {
                    t.widen_integer(word, i.name() == "V_CVT_F64_I32")
                };
                let bits = t.modify_double(mag, sign, scale, clamp);
                let lo = t.lo(bits);
                let hi = t.hi(bits);
                t.set_vreg(dst, lane, lo);
                t.set_vreg(dst + 1, lane, hi);
                return Ok(());
            }
            let sign = t.opk64(op::BITWISE_AND, value, if abs == 0 { SIGN } else { 0 });
            let sign = t.opk64(op::BITWISE_XOR, sign, u64::from(neg) << 63);
            let mut mag = t.opk64(op::BITWISE_AND, value, !SIGN);
            if t.half_mode & 0x40 == 0 {
                let tiny = t.testk64(op::U_LESS_THAN, mag, 1 << 52);
                let zero = t.cu64(0);
                mag = t.sel64(tiny, zero, mag);
            }
            let high = t.hi(mag);
            let exp = t.opk(op::SHIFT_RIGHT_LOGICAL, high, 20);
            if integer {
                let result = t.narrow_integer(sign, mag, exp, i.name() == "V_CVT_I32_F64");
                t.set_vreg(dst, lane, result);
            } else if single {
                let result = t.narrow_float(sign, mag, exp, scale, clamp);
                t.set_vreg(dst, lane, result);
            } else if exponent {
                let result = t.split_double(mag, exp, true);
                t.set_vreg(dst, lane, result);
            } else {
                let result = if i.name() == "V_FREXP_MANT_F64" {
                    t.split_double(mag, exp, false)
                } else {
                    t.integral_double(i.name(), sign, mag, exp)
                };
                let bits = t.modify_double(result, sign, scale, clamp);
                let lo = t.lo(bits);
                let hi = t.hi(bits);
                t.set_vreg(dst, lane, lo);
                t.set_vreg(dst + 1, lane, hi);
            }
            Ok(())
        })
    }
}
