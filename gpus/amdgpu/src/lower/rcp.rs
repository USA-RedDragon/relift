//! PS5 V_RCP_F32. RDNA 2 §12.8 VOP1 #42 specifies one ULP and flushes
//! subnormals, not the exact approximation. gfx1036 and gfx1150 agree on
//! every mantissa; matching the console silicon remains an assumption.
//! `gen/rcp.py` fits the sweep and emits sorted ±1 corrections and digests.
//! Native gfx1036 and gfx1150 captures of V_RCP_IFLAG_F32 (#43) match
//! those #42 digests on wave32 and wave64 (VOP1 VGPR, MODE 0xc0, IEEE off).
//! Neither is PS5 gfx1013. Only the value is shared: #43 can signal integer
//! divide by zero instead of FP exceptions. Compute staging excludes traps
//! and exception enables; hardware register accesses remain unsupported.

use super::tx::Tx;
use relift_gpu_nv::spirv::op;

const TABLE: &[u32] = &include!("rcp.in");
const FIRST: u32 = 32 * 4;

impl Tx {
    /// Find the last packed (mantissa, positive) key no larger than the input.
    fn rcp_correction(&mut self, table: u32, m: u32) -> u32 {
        let last = TABLE.len() as u32 - 1;
        let mut index = self.cu(FIRST);
        for bit in (0..(last - FIRST).ilog2() + 1).rev() {
            let next = self.opk(op::I_ADD, index, 1 << bit);
            let small = self.testk(op::U_LESS_THAN, next, last);
            let end = self.cu(last);
            let next = self.sel(small, next, end);
            let pair = self.m.table_load(table, next);
            let key = self.opk(op::SHIFT_RIGHT_LOGICAL, pair, 1);
            let take = self.test(op::U_LESS_THAN_EQUAL, key, m);
            index = self.sel(take, next, index);
        }
        let pair = self.m.table_load(table, index);
        let key = self.opk(op::SHIFT_RIGHT_LOGICAL, pair, 1);
        let hit = self.test(op::I_EQUAL, key, m);
        let up = self.opk(op::BITWISE_AND, pair, 1);
        let up = self.nz(up);
        let delta = self.selk(up, 1, u32::MAX);
        let zero = self.cu(0);
        self.sel(hit, delta, zero)
    }

    /// The fixed-point cubic uses full x for the linear term, even x
    /// for the higher powers. Accumulate in 1/32 ULP before rounding.
    fn rcp_significand(&mut self, m: u32) -> u32 {
        let table = self.table("ps5-rcp", || TABLE.to_vec());
        let segment = self.opk(op::SHIFT_RIGHT_LOGICAL, m, 18);
        let base = self.opk(op::I_MUL, segment, 4);
        let [a, b, c, d] = [0, 1, 2, 3].map(|offset| {
            let index = self.opk(op::I_ADD, base, offset);
            self.m.table_load(table, index)
        });
        let x = self.opk(op::BITWISE_AND, m, 0x3ffff);
        let x = self.zext(x);
        let b = self.zext(b);
        let linear = self.op64(op::I_MUL, b, x);
        let large = self.testk64(op::U_GREATER_THAN, linear, 1 << 38);
        let bias = self.selk(large, 16383, 24575);
        let bias = self.zext(bias);
        let linear = self.op64(op::I_ADD, linear, bias);
        let step = self.opk64(op::SHIFT_RIGHT_LOGICAL, linear, 15);
        let step = self.lo(step);
        let z = self.opk64(op::SHIFT_RIGHT_LOGICAL, x, 1);
        let zz = self.op64(op::I_MUL, z, z);
        let zz = self.opk64(op::SHIFT_RIGHT_LOGICAL, zz, 10);
        let c = self.zext(c);
        let c = self.opk64(op::SHIFT_LEFT_LOGICAL, c, 17);
        let d = self.zext(d);
        let dz = self.op64(op::I_MUL, d, z);
        let slope = self.op64(op::I_SUB, c, dz);
        let curve = self.op64(op::I_MUL, slope, zz);
        let curve = self.opk64(op::I_ADD, curve, (1 << 38) - (1 << 31));
        let curve = self.opk64(op::SHIFT_RIGHT_LOGICAL, curve, 38);
        let curve = self.lo(curve);
        let a = self.opk(op::I_MUL, a, 8);
        let sum = self.op(op::I_SUB, a, step);
        let sum = self.op(op::I_ADD, sum, curve);
        let sum = self.opk(op::I_ADD, sum, 15);
        let sig = self.opk(op::SHIFT_RIGHT_LOGICAL, sum, 5);
        let correction = self.rcp_correction(table, m);
        self.op(op::I_ADD, sig, correction)
    }

    pub(super) fn ps5_rcp(&mut self, bits: u32) -> u32 {
        let m = self.opk(op::BITWISE_AND, bits, 0x7fffff);
        let sig = self.rcp_significand(m);
        let exp = self.opk(op::BITWISE_AND, bits, 0x7f800000);
        let base = self.cu(252 << 23);
        let offset = self.op(op::I_SUB, base, exp);
        let value = self.op(op::I_ADD, offset, sig);
        let normal = self.testk(op::U_LESS_THAN, exp, 253 << 23);
        let boundary = self.testk(op::I_EQUAL, exp, 253 << 23);
        let power = self.testk(op::I_EQUAL, m, 0);
        let min = self.and_b(boundary, power);
        let edge = self.selk(min, 1 << 23, 0);
        let value = self.sel(normal, value, edge);
        let tiny = self.testk(op::I_EQUAL, exp, 0);
        let inf = self.cu(0x7f800000);
        let value = self.sel(tiny, inf, value);
        let sign = self.opk(op::BITWISE_AND, bits, 0x80000000);
        let value = self.op(op::BITWISE_OR, sign, value);
        let nan = self.is_nan(bits);
        self.sel(nan, bits, value)
    }
}
