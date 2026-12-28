use crate::common::rt::Core;
use relift_ir::{Builder, Reg, Value, Width};

pub const CALLS: [[&str; 2]; 14] = [
    ["lx_fp_add.bits", "lx_fp_add.status"],
    ["lx_fp_sub.bits", "lx_fp_sub.status"],
    ["lx_fp_mul.bits", "lx_fp_mul.status"],
    ["lx_fp_div.bits", "lx_fp_div.status"],
    ["lx_fp_sqrt.bits", "lx_fp_sqrt.status"],
    ["lx_fp_abs.bits", "lx_fp_abs.status"],
    ["lx_fp_neg.bits", "lx_fp_neg.status"],
    ["lx_fp_round.bits", "lx_fp_round.status"],
    ["lx_fp_trunc.bits", "lx_fp_trunc.status"],
    ["lx_fp_ceil.bits", "lx_fp_ceil.status"],
    ["lx_fp_floor.bits", "lx_fp_floor.status"],
    ["lx_fp_cvt_w.bits", "lx_fp_cvt_w.status"],
    ["lx_fp_convert.bits", "lx_fp_convert.status"],
    ["lx_fp_from_int.bits", "lx_fp_from_int.status"],
];

pub const COMPARE: &str = "lx_fp_compare";

pub(crate) struct State<'a> {
    pub core: &'a mut Core,
    pub status: Reg,
}

impl State<'_> {
    pub fn fp(
        &mut self,
        b: &mut Builder,
        op: u32,
        fmt: u32,
        x: Value,
        y: Value,
        g: Option<Value>,
    ) -> Value {
        let index = match op {
            0..=5 => op as usize,
            7 => 6,
            12..=15 => (op - 5) as usize,
            36 => 11,
            32 | 33 if fmt == 20 => 13,
            32 | 33 => 12,
            _ => unreachable!("not a Sail MIPS R2 FP operation"),
        };
        let wide = if op == 32 || op == 33 {
            op == 33
        } else {
            fmt == 17
        };
        let ctl = self.core.get(b, self.status);
        let dbl = b.konst(Width::W32, u128::from(wide));
        let args = [dbl, ctl, x, y];
        let [bits, status] = CALLS[index];
        let result = b.intrinsic(bits, &args, Some(Width::W64));
        let updated = b.intrinsic(status, &args, Some(Width::W32));
        self.core.set(b, self.status, updated, g);
        result
    }

    pub fn compare(
        &mut self,
        b: &mut Builder,
        cond: u32,
        fmt: u32,
        x: Value,
        y: Value,
        g: Option<Value>,
    ) {
        let ctl = self.core.get(b, self.status);
        let dbl = b.konst(Width::W32, u128::from(fmt == 17));
        let test = b.konst(Width::W32, cond.into());
        let updated = b.intrinsic(COMPARE, &[dbl, ctl, x, y, test], Some(Width::W32));
        self.core.set(b, self.status, updated, g);
    }
}
