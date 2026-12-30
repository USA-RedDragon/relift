use super::{Res, Tx, op, unsupported};
use crate::lower::Stage;
use crate::{Inst, Isa};

const TABLE: &[u32; 2033] = &include!("../sqrt.in");
const PARAMETER: u16 = 55;
const CALL: u16 = 57;
const RETURN_VALUE: u16 = 254;

impl Tx {
    pub(super) fn sampled_sqrt_bits(&mut self, bits: u32) -> u32 {
        let id = *self.sqrt_fn.get_or_insert_with(|| self.m.id());
        self.m.emit(CALL, self.u32t, &[id, bits])
    }

    pub(super) fn sqrt(&mut self, i: &Inst) -> Res<()> {
        let plain = i.encoding().name == "ENC_VOP1" && i.field("SRC0").is_some_and(|s| s >= 256);
        let scaled = i.encoding().name == "VOP1_VOP_SDWA" && i.raw[1] & 0xffffff00 == 0x00164600;
        let compute =
            self.stage == Stage::Compute && self.waves.is_some() && self.guarded && self.wave64;
        if i.isa != Isa::Ps5
            || self.half_mode != 0xc0
            || self.ieee
            || !(compute && (plain || scaled)
                || self.pixel_sqrt && self.stage == Stage::Pixel && plain)
        {
            return unsupported(i, "requires guarded wave64 c0 VGPR or SDWA NEG x2");
        }
        let src = if scaled {
            i.raw[1] & 255
        } else {
            i.field("SRC0").unwrap() - 256
        };
        let dst = i.field("VDST").unwrap();
        let exec = self.sreg(super::EXEC_LO);
        let id = *self.sqrt_fn.get_or_insert_with(|| self.m.id());
        self.lanes(exec, |t, lane| {
            let mut bits = t.vreg(src, lane);
            if scaled {
                bits = t.opk(op::BITWISE_XOR, bits, 0x80000000);
            }
            let mut result = t.m.emit(CALL, t.u32t, &[id, bits]);
            if scaled {
                let mag = t.opk(op::BITWISE_AND, result, 0x7fffffff);
                let zero = t.testk(op::I_EQUAL, mag, 0);
                let special = t.testk(op::U_GREATER_THAN_EQUAL, mag, 0x7f800000);
                let twice = t.opk(op::I_ADD, result, 0x800000);
                result = t.sel(special, result, twice);
                result = t.selk_keep(zero, 0, result);
            }
            t.set_vreg(dst, lane, result);
            Ok(())
        })
    }

    pub(in crate::lower) fn emit_sqrt(&mut self, id: u32) {
        let u = self.u32t;
        let ty = self.m.t_fn_args(u, &[u]);
        self.m.emit_void(op::FUNCTION, &[u, id, 0, ty]);
        let bits = self.m.emit(PARAMETER, u, &[]);
        let label = self.m.id();
        self.m.emit_void(op::LABEL, &[label]);
        let table = self.table("ps5-sqrt", || TABLE.to_vec());
        let mag = self.opk(op::BITWISE_AND, bits, 0x7fffffff);
        let exponent = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let key = self.opk(op::BITWISE_XOR, mag, 0x800000);
        let key = self.opk(op::BITWISE_AND, key, 0xffffff);
        let index = self.opk(op::SHIFT_RIGHT_LOGICAL, key, 19);
        let base = self.opk(op::I_MUL, index, 4);
        let [a, b, c, d] = [0, 1, 2, 3].map(|offset| {
            let index = self.opk(op::I_ADD, base, offset);
            self.m.table_load(table, index)
        });
        let x = self.opk(op::BITWISE_AND, key, 0x7ffff);
        let x = self.zext(x);
        let b = self.zext(b);
        let linear = self.op64(op::I_MUL, b, x);
        let large = self.testk64(op::U_GREATER_THAN, linear, 1 << 42);
        let rounding = self.selk(large, 1 << 18, 1 << 17);
        let rounding = self.zext(rounding);
        let linear = self.op64(op::I_ADD, linear, rounding);
        let step = self.opk64(op::SHIFT_RIGHT_LOGICAL, linear, 19);
        let step = self.lo(step);
        let z = self.opk64(op::SHIFT_RIGHT_LOGICAL, x, 2);
        let square = self.op64(op::I_MUL, z, z);
        let square = self.opk64(op::SHIFT_RIGHT_LOGICAL, square, 11);
        let c = self.zext(c);
        let c = self.opk64(op::SHIFT_LEFT_LOGICAL, c, 17);
        let d = self.zext(d);
        let dz = self.op64(op::I_MUL, d, z);
        let slope = self.op64(op::I_SUB, c, dz);
        let curve = self.op64(op::I_MUL, slope, square);
        let curve = self.opk64(op::SHIFT_RIGHT_LOGICAL, curve, 40);
        let curve = self.lo(curve);
        let delta = self.op(op::I_SUB, a, step);
        let delta = self.op(op::I_ADD, delta, curve);
        let delta = self.opk(op::I_ADD, delta, 16);
        let delta = self.opk(op::SHIFT_RIGHT_LOGICAL, delta, 5);
        let e = self.opk(op::I_ADD, exponent, 129);
        let e = self.opk(op::SHIFT_RIGHT_LOGICAL, e, 1);
        let e = self.opk(op::SHIFT_LEFT_LOGICAL, e, 23);
        let normal = self.op(op::I_SUB, e, delta);
        let correction = self.cubic_correction(table, 128, 512, key);
        let normal = self.op(op::I_ADD, normal, correction);
        let negative = self.test(op::I_NOT_EQUAL, mag, bits);
        let value = self.selk_keep(negative, 0xffc00000, normal);
        let tiny = self.testk(op::I_EQUAL, exponent, 0);
        let sign = self.opk(op::BITWISE_AND, bits, 0x80000000);
        let value = self.sel(tiny, sign, value);
        let nan = self.testk(op::U_GREATER_THAN, mag, 0x7f800000);
        let pos_inf = self.testk(op::I_EQUAL, bits, 0x7f800000);
        let special = self.sel(pos_inf, bits, value);
        let result = self.sel(nan, bits, special);
        self.m.emit_void(RETURN_VALUE, &[result]);
        self.m.emit_void(op::FUNCTION_END, &[]);
    }
}
