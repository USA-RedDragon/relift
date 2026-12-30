//! V_LOG_F32 wave32/64 captures agree on gfx1036 and gfx1150, neither
//! the PS5's gfx1013. Only gfx1036 has SDWA; its plain dword form agrees
//! with VOP1 for every input. RDNA3 lacks SDWA. See `gen/log.py`.

use super::cubic::LogExpTable;
use super::tx::Tx;
use relift_gpu_nv::spirv::{glsl, op};

pub(super) const TABLE: &[u32] = &include!("log.in");

impl Tx {
    fn log_coefficients(&mut self, table: LogExpTable, segment: u32) -> [u32; 4] {
        let base = self.opk(op::I_MUL, segment, 4);
        [0, 1, 2, 3].map(|offset| {
            let index = self.opk(op::I_ADD, base, offset);
            let word = table.load(self, index);
            self.sext(word)
        })
    }

    /// Main cubic in Q30, with an extra split in the second interval.
    fn log_main(&mut self, table: LogExpTable, m: u32, exponent: u32, delta: u32) -> u32 {
        let segment = self.opk(op::SHIFT_RIGHT_LOGICAL, m, 18);
        let half = self.opk(op::SHIFT_RIGHT_LOGICAL, m, 17);
        let split = self.testk(op::I_EQUAL, half, 3);
        let extra = self.cu(32);
        let segment = self.sel(split, extra, segment);
        let [a, b, c, d] = self.log_coefficients(table, segment);
        let x = self.opk(op::BITWISE_AND, m, 0x3ffff);
        let x = self.zext(x);
        let square = self.op64(op::I_MUL, x, x);
        let square = self.opk64(op::SHIFT_RIGHT_LOGICAL, square, 12);
        let linear = self.op64(op::I_MUL, b, x);
        let linear = self.opk64(op::SHIFT_RIGHT_LOGICAL, linear, 16);
        let dx = self.op64(op::I_MUL, d, x);
        let dx = self.opk64(op::SHIFT_RIGHT_ARITHMETIC, dx, 18);
        let slope = self.op64(op::I_ADD, c, dx);
        let curve = self.op64(op::I_MUL, square, slope);
        let curve = self.opk64(op::SHIFT_RIGHT_ARITHMETIC, curve, 33);
        let fraction = self.op64(op::I_ADD, a, linear);
        let fraction = self.op64(op::I_ADD, fraction, curve);
        let delta = self.sext(delta);
        let fraction = self.op64(op::I_ADD, fraction, delta);
        let e = self.opk(op::I_SUB, exponent, 127);
        let e = self.sext(e);
        let whole = self.opk64(op::SHIFT_LEFT_LOGICAL, e, 30);
        self.op64(op::I_ADD, whole, fraction)
    }

    /// Near one, distance bands change the fixed-point scale of each term.
    fn log_inner(&mut self, table: LogExpTable, distance: u32, below: u32) -> (u32, u32) {
        let high = self.opk(op::BITWISE_OR, distance, 256);
        let g = self.ext(self.u32t, glsl::FIND_U_MSB, &[high]);
        let base = self.selk(below, 35, 25);
        let segment = self.op(op::I_ADD, base, g);
        let [a, b, c, d] = self.log_coefficients(table, segment);
        let small = self.testk(op::U_LESS_THAN, g, 10);
        let medium = self.testk(op::U_LESS_THAN, g, 14);
        let top = self.selk(medium, 13, 17);
        let nine = self.cu(9);
        let top = self.sel(small, nine, top);
        let gap = self.op(op::I_SUB, top, g);
        let twice = self.opk(op::I_MUL, gap, 2);
        let width = self.cu(24);
        let width = self.op(op::I_SUB, width, twice);
        let x = self.zext(distance);
        let square = self.op64(op::I_MUL, x, x);
        let square = self.opk64(op::SHIFT_LEFT_LOGICAL, square, 4);
        let shift = self.opk(op::I_SUB, top, 9);
        let shift = self.opk(op::I_MUL, shift, 2);
        let square = self.op64(op::SHIFT_RIGHT_LOGICAL, square, shift);
        let linear = self.op64(op::I_MUL, x, b);
        let right = self.opk(op::I_SUB, top, 3);
        let linear = self.op64(op::SHIFT_RIGHT_LOGICAL, linear, right);
        let left = self.opk(op::I_ADD, gap, 8);
        let linear = self.op64(op::SHIFT_LEFT_LOGICAL, linear, left);
        let dx = self.op64(op::I_MUL, x, d);
        let shift = self.opk(op::I_ADD, g, 1);
        let dx = self.op64(op::SHIFT_RIGHT_ARITHMETIC, dx, shift);
        let slope = self.op64(op::I_ADD, c, dx);
        let curve = self.op64(op::I_MUL, square, slope);
        let curve = self.op64(op::SHIFT_RIGHT_ARITHMETIC, curve, width);
        let sum = self.op64(op::I_ADD, a, linear);
        let value = self.op64(op::I_ADD, sum, curve);
        let scale = self.selk(below, 59, 58);
        let scale = self.op(op::I_SUB, scale, g);
        (value, scale)
    }

    /// Pack a magnitude with a directed last bit, excluding the tiny lookup.
    fn log_pack(&mut self, magnitude: u32, scale: u32, ceil: u32, below: u32) -> u32 {
        let high = self.opk64(op::SHIFT_RIGHT_LOGICAL, magnitude, 23);
        let high = self.lo(high);
        let high = self.opk(op::BITWISE_OR, high, 1);
        let shift = self.ext(self.u32t, glsl::FIND_U_MSB, &[high]);
        let bit = self.bit(ceil);
        let bit = self.zext(bit);
        let bias = self.op64(op::SHIFT_LEFT_LOGICAL, bit, shift);
        let bias = self.op64(op::I_SUB, bias, bit);
        let value = self.op64(op::I_ADD, magnitude, bias);
        let value = self.op64(op::SHIFT_RIGHT_LOGICAL, value, shift);
        let value = self.lo(value);
        let base = self.opk(op::I_ADD, shift, 149);
        let base = self.op(op::I_SUB, base, scale);
        let base = self.opk(op::SHIFT_LEFT_LOGICAL, base, 23);
        let result = self.op(op::I_ADD, base, value);
        let sign = self.selk(below, 0x80000000, 0);
        self.op(op::BITWISE_OR, result, sign)
    }

    pub(super) fn ps5_log(&mut self, bits: u32) -> u32 {
        if let Some(call) = self.outline(crate::lower::tx::projected::Exact::Log, bits) {
            return call;
        }
        let table = self.logexp_table("ps5-log", TABLE, 0);
        let mag = self.opk(op::BITWISE_AND, bits, 0x7fffffff);
        let exponent = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let m = self.opk(op::BITWISE_AND, mag, 0x7fffff);
        let below = self.testk(op::U_LESS_THAN, mag, 0x3f800000);
        let one = self.cu(0x3f800000);
        let distance = self.op(op::I_SUB, one, mag);
        let distance = self.sel(below, distance, m);
        let near = self.opk(op::I_SUB, mag, 0x3f7c0001);
        let near = self.testk(op::U_LESS_THAN, near, 0x7ffff);
        let distance = self.opk(op::BITWISE_AND, distance, 0x3ffff);
        let base = self.selk(below, 0x840000, 0x800000);
        let key = self.op(op::I_ADD, base, distance);
        let key = self.sel(near, key, m);
        let delta = self.cubic_probes(table, 340, 3456, key);
        let main = self.log_main(table, m, exponent, delta);
        let zero = self.cu64(0);
        let abs = self.op64(op::I_SUB, zero, main);
        let abs = self.sel64(below, abs, main);
        let (inner, scale) = self.log_inner(table, distance, below);
        let abs = self.sel64(near, inner, abs);
        let normal = self.cu(30);
        let scale = self.sel(near, scale, normal);
        let ceil = self.or_b(near, below);
        let packed = self.log_pack(abs, scale, ceil, below);
        let corrected = self.op(op::I_ADD, packed, delta);
        let packed = self.sel(near, corrected, packed);
        let base = self.selk(below, 276, 212);
        let index = self.opk(op::BITWISE_AND, distance, 63);
        let index = self.op(op::I_ADD, base, index);
        let tiny = table.load(self, index);
        let close = self.testk(op::U_LESS_THAN, distance, 64);
        let tiny_case = self.and_b(near, close);
        let value = self.sel(tiny_case, tiny, packed);
        let negative = self.test(op::I_NOT_EQUAL, mag, bits);
        let invalid = self.cu(0xffc00000);
        let value = self.sel(negative, invalid, value);
        let flushed = self.testk(op::I_EQUAL, exponent, 0);
        let minus_inf = self.cu(0xff800000);
        let value = self.sel(flushed, minus_inf, value);
        let special = self.testk(op::U_GREATER_THAN_EQUAL, mag, 0x7f800000);
        let neg_inf = self.testk(op::I_EQUAL, bits, 0xff800000);
        let special_value = self.sel(neg_inf, invalid, bits);
        self.sel(special, special_value, value)
    }
}
