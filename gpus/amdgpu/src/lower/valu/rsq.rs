use super::{Res, Tx, op, unsupported};
use crate::lower::Stage;
use crate::{Inst, Isa};

use crate::lower::{
    PS5_COS_TABLE_ABI, PS5_COS_TABLE_BASE, PS5_COS_TABLE_WORDS, PS5_RSQ_TABLE_ABI,
    PS5_RSQ_TABLE_BINDING, PS5_RSQ_TABLE_WORDS,
};

const STORAGE_BUFFER: u32 = 12;
const COEFFICIENTS: u32 = 64 * 6;
const BUCKETS: u32 = 512;

impl Tx {
    pub(super) fn rsq(&mut self, i: &Inst) -> Res<()> {
        let src = i.field("SRC0").unwrap_or(0);
        let compute =
            self.stage == Stage::Compute && self.waves.is_some() && self.guarded && self.wave64;
        let vertex = self.stage == Stage::Vertex && self.ngg_arithmetic;
        if i.isa != Isa::Ps5
            || i.encoding().name != "ENC_VOP1"
            || src < 256
            || !(compute || vertex || self.pixel_rsq && self.flush)
            || self.half_mode != 0xc0
            || self.ieee
        {
            return unsupported(
                i,
                "requires guarded live-v2 compute or NGG wave64 VOP1 VGPR, FLOAT_MODE 0xc0 and IEEE off",
            );
        }
        let dst = i.field("VDST").unwrap_or(0);
        let exec = self.sreg(super::EXEC_LO);
        self.lanes(exec, |t, lane| {
            let src = t.vreg(src - 256, lane);
            let result = t.rsq_bits(src);
            t.set_vreg(dst, lane, result);
            Ok(())
        })
    }

    pub(super) fn ps5_table(&mut self) -> u32 {
        if self.pixel_rsq || self.gfx_trig {
            return self.pixel_math_table();
        }
        if let Some(&table) = self.tables.get("ps5-math") {
            return table;
        }
        let words = if self.ps5_cos {
            self.table_abi = PS5_COS_TABLE_ABI;
            PS5_COS_TABLE_BASE + PS5_COS_TABLE_WORDS
        } else {
            self.table_abi = PS5_RSQ_TABLE_ABI;
            PS5_RSQ_TABLE_WORDS
        };
        let arr = self.m.t_array(self.u32t, words);
        self.m.deco(arr, 6, &[4]);
        let block = self.m.t_struct_unique(&[arr]);
        self.m.deco(block, 2, &[]);
        self.m.member_deco(block, 0, 35, &[0]);
        let ptr = self.m.t_ptr(STORAGE_BUFFER, block);
        let table = self.m.global(ptr, STORAGE_BUFFER);
        self.m.deco(table, 34, &[0]);
        self.m.deco(table, 33, &[PS5_RSQ_TABLE_BINDING]);
        self.m.deco(table, 24, &[]);
        self.tables.insert("ps5-math", table);
        table
    }

    pub(in crate::lower) fn ps5_table_word(&mut self, table: u32, index: u32) -> u32 {
        let zero = self.cu(0);
        let ty = self.m.t_ptr(STORAGE_BUFFER, self.u32t);
        let p = self.m.emit(op::ACCESS_CHAIN, ty, &[table, zero, index]);
        self.m.emit(op::LOAD, self.u32t, &[p])
    }

    fn rsq_mantissa(&mut self, key: u32) -> u32 {
        let table = self.ps5_table();
        let start = if self.pixel_rsq || self.gfx_trig {
            crate::lower::LOGEXP_WORDS
        } else {
            0
        };
        let segment = self.opk(op::SHIFT_RIGHT_LOGICAL, key, 18);
        let base = self.opk(op::I_MUL, segment, 6);
        let [a, b, c, d, carry, bias] = [0, 1, 2, 3, 4, 5].map(|offset| {
            let index = self.opk(op::I_ADD, base, start + offset);
            self.ps5_table_word(table, index)
        });
        let x = self.opk(op::BITWISE_AND, key, 0x3ffff);
        let x = self.zext(x);
        let b = self.zext(b);
        let linear = self.op64(op::I_MUL, b, x);
        let large = self.testk64(op::U_GREATER_THAN, linear, 1 << 38);
        let rounding = self.selk(large, 16383, 24575);
        let rounding = self.zext(rounding);
        let linear = self.op64(op::I_ADD, linear, rounding);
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
        let carry = self.zext(carry);
        let curve = self.op64(op::I_SUB, curve, carry);
        let curve = self.opk64(op::SHIFT_RIGHT_ARITHMETIC, curve, 38);
        let curve = self.lo(curve);
        let a = self.opk(op::I_MUL, a, 8);
        let sum = self.op(op::I_SUB, a, step);
        let sum = self.op(op::I_ADD, sum, curve);
        let sum = self.op(op::I_ADD, sum, bias);
        let sig = self.opk(op::SHIFT_RIGHT_ARITHMETIC, sum, 5);
        let correction = self.cubic_lookup(
            |t, i| t.ps5_table_word(table, i),
            start + COEFFICIENTS,
            BUCKETS,
            key,
        );
        self.op(op::I_ADD, sig, correction)
    }

    pub(in crate::lower) fn rsq_bits(&mut self, bits: u32) -> u32 {
        if let Some(call) = self.outline(crate::lower::tx::projected::Exact::Rsq, bits) {
            self.ps5_table();
            return call;
        }
        let mag = self.opk(op::BITWISE_AND, bits, 0x7fff_ffff);
        let m = self.opk(op::BITWISE_AND, mag, 0x7f_ffff);
        let e = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let e1 = self.opk(op::I_ADD, e, 1);
        let parity = self.opk(op::BITWISE_AND, e1, 1);
        let parity = self.opk(op::SHIFT_LEFT_LOGICAL, parity, 23);
        let key = self.op(op::BITWISE_OR, parity, m);
        let sig = self.rsq_mantissa(key);
        let half = self.opk(op::SHIFT_RIGHT_LOGICAL, e1, 1);
        let origin = self.cu(190);
        let base = self.op(op::I_SUB, origin, half);
        let base = self.opk(op::SHIFT_LEFT_LOGICAL, base, 23);
        let normal = self.op(op::I_ADD, base, sig);
        let inf = self.testk(op::I_EQUAL, mag, 0x7f80_0000);
        let value = self.selk_keep(inf, 0, normal);
        let negative = self.test(op::I_NOT_EQUAL, mag, bits);
        let value = self.selk_keep(negative, 0xffc0_0000, value);
        let tiny = self.testk(op::I_EQUAL, e, 0);
        let sign = self.opk(op::BITWISE_AND, bits, 0x8000_0000);
        let infinity = self.opk(op::BITWISE_OR, sign, 0x7f80_0000);
        let value = self.sel(tiny, infinity, value);
        let nan = self.testk(op::U_GREATER_THAN, mag, 0x7f80_0000);
        self.sel(nan, bits, value)
    }
}
