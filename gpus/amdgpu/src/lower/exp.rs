//! V_EXP_F32 on gfx1036 and gfx1150, neither the PS5's gfx1013.
//! Wave32 and wave64 agree for all inputs in MODE 0xc0, IEEE off.
//! `gen/exp.py` fits a cubic and corrects ties using the captured bits.

use super::tx::Tx;
use relift_gpu_nv::spirv::op;

pub(super) const TABLE: &[u32] = &include!("exp.in");

impl Tx {
    /// Evaluate 2^fraction in 1/32 ULP. Only the linear term uses all 24 local bits.
    fn exp_significand(&mut self, fraction: u32) -> u32 {
        let table = self.logexp_table("ps5-exp", TABLE, super::log::TABLE.len() as u32);
        let segment = self.opk(op::SHIFT_RIGHT_LOGICAL, fraction, 24);
        let base = self.opk(op::I_MUL, segment, 4);
        let [a, b, c, d] = [0, 1, 2, 3].map(|offset| {
            let index = self.opk(op::I_ADD, base, table.offset(offset));
            table.load(self, index)
        });
        let x = self.opk(op::BITWISE_AND, fraction, 0xffffff);
        let z = self.opk(op::SHIFT_RIGHT_LOGICAL, x, 6);
        let x = self.zext(x);
        let b = self.zext(b);
        let linear = self.op64(op::I_MUL, b, x);
        let small = self.testk64(op::U_LESS_THAN, linear, 1 << 47);
        let bias = self.selk(small, 1 << 22, 1 << 23);
        let bias = self.zext(bias);
        let linear = self.op64(op::I_ADD, linear, bias);
        let step = self.opk64(op::SHIFT_RIGHT_LOGICAL, linear, 24);
        let step = self.lo(step);
        let dz = self.op(op::I_MUL, d, z);
        let slope = self.op(op::I_ADD, c, dz);
        let slope = self.zext(slope);
        let z = self.zext(z);
        let zz = self.op64(op::I_MUL, z, z);
        let zz = self.opk64(op::SHIFT_RIGHT_LOGICAL, zz, 12);
        let curve = self.op64(op::I_MUL, slope, zz);
        let curve = self.opk64(op::SHIFT_RIGHT_LOGICAL, curve, 38);
        let curve = self.lo(curve);
        let sum = self.op(op::I_ADD, a, step);
        let sum = self.op(op::I_ADD, sum, curve);
        let sum = self.opk(op::I_ADD, sum, 16);
        let key = self.opk(op::SHIFT_RIGHT_LOGICAL, fraction, 5);
        let correction = self.cubic_probes(table, 128, 4096, key);
        let sum = self.op(op::I_ADD, sum, correction);
        self.opk(op::SHIFT_RIGHT_LOGICAL, sum, 5)
    }

    /// Reduce to 29 fractional bits, complementing rather than negating negatives.
    pub(super) fn ps5_exp(&mut self, bits: u32) -> u32 {
        if let Some(call) = self.outline(crate::lower::tx::projected::Exact::Exp, bits) {
            return call;
        }
        let mag = self.opk(op::BITWISE_AND, bits, 0x7fffffff);
        let neg = self.test(op::I_NOT_EQUAL, mag, bits);
        let exp = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let shift = self.opk(op::I_SUB, exp, 97);
        let shift = self.opk(op::BITWISE_AND, shift, 63);
        let shift = self.zext(shift);
        let m = self.opk(op::BITWISE_AND, bits, 0x7fffff);
        let m = self.opk(op::BITWISE_OR, m, 1 << 23);
        let m = self.zext(m);
        let fixed = self.op64(op::SHIFT_LEFT_LOGICAL, m, shift);
        let fixed = self.opk64(op::SHIFT_RIGHT_LOGICAL, fixed, 24);
        let inverted = self.not64(fixed);
        let fixed = self.sel64(neg, inverted, fixed);
        let whole = self.opk64(op::SHIFT_RIGHT_LOGICAL, fixed, 29);
        let whole = self.lo(whole);
        let base = self.opk(op::I_ADD, whole, 126);
        let base = self.opk(op::SHIFT_LEFT_LOGICAL, base, 23);
        let low = self.lo(fixed);
        let fraction = self.opk(op::BITWISE_AND, low, 0x1fff_ffff);
        let sig = self.exp_significand(fraction);
        let value = self.op(op::I_ADD, base, sig);
        let tiny = self.testk(op::U_LESS_THAN, exp, 103);
        let one = self.cu(0x3f800000);
        let value = self.sel(tiny, one, value);
        let limit = self.selk(neg, 0x42fc0000, 0x42ffffff);
        let saturated = self.test(op::U_GREATER_THAN, mag, limit);
        let edge = self.selk(neg, 0, 0x7f800000);
        let value = self.sel(saturated, edge, value);
        let nan = self.testk(op::U_GREATER_THAN, mag, 0x7f800000);
        self.sel(nan, bits, value)
    }
}
