//! RDNA VOP1 3–4, 15–16 and 21–22, and the corresponding VOP3 forms.
//! Convert bit fields so host denormals and float-to-integer overflow
//! never affect the guest. All shifts are bounded before selection.

use super::{FRACTION, INF, SIGN};
use crate::lower::tx::Tx;
use relift_gpu_nv::spirv::{glsl, op};

const F32_INF: u32 = 0x7f80_0000;
const HIDDEN: u32 = 1 << 23;

impl Tx {
    /// The leading one is implicit in a normal binary64 result. An
    /// integer with leading bit n therefore contributes exponent 1023+n.
    pub(super) fn widen_integer(&mut self, value: u32, signed: bool) -> (u32, u32) {
        let zero = self.cu(0);
        let (mag, sign) = if signed {
            let negative = self.testk(op::S_LESS_THAN, value, 0);
            let negated = self.op(op::I_SUB, zero, value);
            let sign = self.opk(op::BITWISE_AND, value, 1 << 31);
            (self.sel(negative, negated, value), self.pair(zero, sign))
        } else {
            (value, self.cu64(0))
        };
        let bits = self.normalize_word(mag, 1054);
        (bits, sign)
    }

    fn normalize_word(&mut self, mag: u32, bias: u32) -> u32 {
        let leading = self.clz(mag);
        let shift = self.opk(op::I_ADD, leading, 21);
        let wide = self.zext(mag);
        let aligned = self.op64(op::SHIFT_LEFT_LOGICAL, wide, shift);
        let fraction = self.opk64(op::BITWISE_AND, aligned, FRACTION);
        let top = self.cu(bias);
        let biased = self.op(op::I_SUB, top, leading);
        let exp = self.opk(op::SHIFT_LEFT_LOGICAL, biased, 20);
        let zero = self.cu(0);
        let field = self.pair(zero, exp);
        let bits = self.op64(op::BITWISE_OR, field, fraction);
        let nz = self.nz(mag);
        let empty = self.cu64(0);
        self.sel64(nz, bits, empty)
    }

    pub(super) fn widen_float(&mut self, value: u32) -> (u32, u32) {
        let zero = self.cu(0);
        let sign = self.opk(op::BITWISE_AND, value, 1 << 31);
        let sign = self.pair(zero, sign);
        let mag = self.opk(op::BITWISE_AND, value, 0x7fff_ffff);
        let special = self.testk(op::U_GREATER_THAN_EQUAL, mag, F32_INF);
        let bias = self.selk(special, 2047 - 255, 1023 - 127);
        let field = self.opk(op::SHIFT_LEFT_LOGICAL, bias, 20);
        let field = self.pair(zero, field);
        let wide = self.zext(mag);
        let aligned = self.opk64(op::SHIFT_LEFT_LOGICAL, wide, 29);
        let normal = self.op64(op::I_ADD, aligned, field);
        let sub = self.testk(op::U_LESS_THAN, mag, HIDDEN);
        let tiny = if self.input_denorm {
            self.normalize_word(mag, 1054 - 149)
        } else {
            self.cu64(0)
        };
        (self.sel64(sub, tiny, normal), sign)
    }

    /// Truncate toward zero, saturate outside the integer domain and
    /// return zero for NaN. Negating the signed limit wraps to itself.
    pub(super) fn narrow_integer(&mut self, sign: u32, mag: u32, exp: u32, signed: bool) -> u32 {
        let zero = self.cu(0);
        let negative = self.nz64(sign);
        let top = self.cu(1075);
        let distance = self.op(op::I_SUB, top, exp);
        let shift = self.opk(op::BITWISE_AND, distance, 63);
        let mant = self.opk64(op::BITWISE_AND, mag, FRACTION);
        let mant = self.opk64(op::BITWISE_OR, mant, 1 << 52);
        let bits = self.op64(op::SHIFT_RIGHT_LOGICAL, mant, shift);
        let word = self.lo(bits);
        let small = self.testk(op::U_LESS_THAN, exp, 1023);
        let value = self.sel(small, zero, word);
        let result = if signed {
            let overflow = self.testk(op::U_GREATER_THAN_EQUAL, exp, 1054);
            let limit = self.selk(negative, 0x8000_0000, 0x7fff_ffff);
            let negated = self.op(op::I_SUB, zero, value);
            let result = self.sel(negative, negated, value);
            self.sel(overflow, limit, result)
        } else {
            let overflow = self.testk(op::U_GREATER_THAN_EQUAL, exp, 1055);
            let max = self.cu(u32::MAX);
            let result = self.sel(overflow, max, value);
            self.sel(negative, zero, result)
        };
        let nan = self.testk64(op::U_GREATER_THAN, mag, INF);
        self.sel(nan, zero, result)
    }

    /// A normal result discards 29 bits. Subnormals discard an extra
    /// bit per exponent step below -126; beyond 53 bits only sticky
    /// matters, so shift 54 represents all smaller nonzero magnitudes.
    /// With output flushing gfx1036 rounds at normal precision first;
    /// a carry from exponent -127 can still produce the minimum normal.
    fn rounded_single(&mut self, sign: u32, mag: u32, exp: u32) -> u32 {
        let zero = self.cu(0);
        let mant = self.opk64(op::BITWISE_AND, mag, FRACTION);
        let with_bit = self.opk64(op::BITWISE_OR, mant, 1 << 52);
        let normal = self.nz(exp);
        let mant = self.sel64(normal, with_bit, mant);
        let tiny = self.testk(op::U_LESS_THAN, exp, 897);
        let top = self.cu(897 + 29);
        let distance = self.op(op::I_SUB, top, exp);
        let bound = self.cu(54);
        let distance = self.ext(self.u32t, glsl::U_MIN, &[distance, bound]);
        let regular = self.cu(29);
        let shift = if self.output_denorm {
            self.sel(tiny, distance, regular)
        } else {
            regular
        };
        let truncated = self.op64(op::SHIFT_RIGHT_LOGICAL, mant, shift);
        let restored = self.op64(op::SHIFT_LEFT_LOGICAL, truncated, shift);
        let rem = self.op64(op::I_SUB, mant, restored);
        let word = self.lo(truncated);
        let negative = self.nz64(sign);
        let mode = self.half_mode & 3;
        let up = match mode {
            0 => {
                let pos = self.opk(op::I_SUB, shift, 1);
                let one = self.cu64(1);
                let half = self.op64(op::SHIFT_LEFT_LOGICAL, one, pos);
                let tie = self.test(op::I_EQUAL, rem, half);
                let odd = self.opk(op::BITWISE_AND, word, 1);
                let odd = self.nz(odd);
                let tie_up = self.and_b(tie, odd);
                let above = self.test(op::U_GREATER_THAN, rem, half);
                let inc = self.or_b(above, tie_up);
                self.bit(inc)
            }
            1 | 2 => {
                let away = self.testk64(op::I_EQUAL, sign, if mode == 1 { 0 } else { SIGN });
                let tail = self.nz64(rem);
                let inc = self.and_b(away, tail);
                self.bit(inc)
            }
            _ => zero,
        };
        let biased = self.opk(op::I_SUB, exp, 897);
        let field = self.opk(op::SHIFT_LEFT_LOGICAL, biased, 23);
        let field = self.sel(tiny, zero, field);
        let base = self.op(op::I_ADD, field, word);
        let mut rounded = self.op(op::I_ADD, base, up);
        if !self.output_denorm {
            let last = self.testk(op::I_EQUAL, exp, 896);
            let carry = self.testk(op::I_EQUAL, rounded, HIDDEN << 1);
            let into_normal = self.and_b(last, carry);
            let near = self.selk(into_normal, HIDDEN, 0);
            rounded = self.sel(tiny, near, rounded);
        }
        let inf = self.cu(F32_INF);
        let limit = match mode {
            0 => inf,
            1 => self.selk(negative, F32_INF - 1, F32_INF),
            2 => self.selk(negative, F32_INF, F32_INF - 1),
            _ => self.cu(F32_INF - 1),
        };
        let overflow = self.testk(op::U_GREATER_THAN, exp, 1150);
        let bounded = self.sel(overflow, limit, rounded);
        let exact_inf = self.testk64(op::I_EQUAL, mag, INF);
        self.sel(exact_inf, inf, bounded)
    }

    pub(super) fn narrow_float(
        &mut self,
        sign: u32,
        mag: u32,
        exp: u32,
        scale: u32,
        clamp: bool,
    ) -> u32 {
        let mut rounded = self.rounded_single(sign, mag, exp);
        let mut sign = self.hi(sign);
        let zero = self.cu(0);
        let inf = self.cu(F32_INF);
        if !self.output_denorm {
            let sub = self.testk(op::I_EQUAL, rounded, 0);
            rounded = self.sel(sub, zero, rounded);
            if !self.ieee && scale != 0 {
                let delta = if scale == 3 {
                    0u32.wrapping_sub(HIDDEN)
                } else {
                    scale << 23
                };
                let scaled = self.opk(op::I_ADD, rounded, delta);
                let negative = self.nz(sign);
                let limit = match self.half_mode & 3 {
                    0 => inf,
                    1 => self.selk(negative, F32_INF - 1, F32_INF),
                    2 => self.selk(negative, F32_INF, F32_INF - 1),
                    _ => self.cu(F32_INF - 1),
                };
                let bounded = self.ext(self.u32t, glsl::U_MIN, &[scaled, limit]);
                let infinite = self.test(op::I_EQUAL, rounded, inf);
                let bounded = self.sel(infinite, inf, bounded);
                let tiny = self.testk(op::U_LESS_THAN, bounded, HIDDEN);
                let flush = self.or_b(sub, tiny);
                rounded = self.sel(flush, zero, bounded);
                sign = self.sel(sub, zero, sign);
            }
        }
        let mut result = self.op(op::BITWISE_OR, rounded, sign);
        if clamp {
            let one = self.cu(0x3f80_0000);
            let bounded = self.ext(self.u32t, glsl::U_MIN, &[rounded, one]);
            let neg = self.nz(sign);
            result = self.sel(neg, zero, bounded);
        }
        let nan = self.testk64(op::U_GREATER_THAN, mag, INF);
        let on_nan = if clamp && self.dx10_clamp == Some(true) {
            zero
        } else {
            let shifted = self.opk64(op::SHIFT_RIGHT_LOGICAL, mag, 29);
            let low = self.lo(shifted);
            let payload = self.opk(op::BITWISE_AND, low, HIDDEN - 1);
            let empty = self.testk(op::I_EQUAL, payload, 0);
            let quiet = self.opk(op::BITWISE_OR, payload, HIDDEN >> 1);
            let bits = if self.ieee {
                quiet
            } else {
                self.sel(empty, quiet, payload)
            };
            let bits = self.op(op::BITWISE_OR, bits, inf);
            self.op(op::BITWISE_OR, bits, sign)
        };
        self.sel(nan, on_nan, result)
    }
}
