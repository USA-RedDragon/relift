use crate::common::rt::Core;
use relift_ir::{Builder, CmpOp, Reg, Value, Width};

pub const CALLS: [[&str; 2]; 14] = [
    ["lx_fp_add.pure_bits", "lx_fp_add.pure_status"],
    ["lx_fp_sub.pure_bits", "lx_fp_sub.pure_status"],
    ["lx_fp_mul.pure_bits", "lx_fp_mul.pure_status"],
    ["lx_fp_div.pure_bits", "lx_fp_div.pure_status"],
    ["lx_fp_sqrt.pure_bits", "lx_fp_sqrt.pure_status"],
    ["lx_fp_abs.pure_bits", "lx_fp_abs.pure_status"],
    ["lx_fp_neg.pure_bits", "lx_fp_neg.pure_status"],
    ["lx_fp_round.pure_bits", "lx_fp_round.pure_status"],
    ["lx_fp_trunc.pure_bits", "lx_fp_trunc.pure_status"],
    ["lx_fp_ceil.pure_bits", "lx_fp_ceil.pure_status"],
    ["lx_fp_floor.pure_bits", "lx_fp_floor.pure_status"],
    ["lx_fp_cvt_w.pure_bits", "lx_fp_cvt_w.pure_status"],
    ["lx_fp_convert.pure_bits", "lx_fp_convert.pure_status"],
    ["lx_fp_from_int.pure_bits", "lx_fp_from_int.pure_status"],
];

pub const FAULT: u32 = 0x2000;
pub const LAST_FAULT: u32 = FAULT + 63;
pub const COMPARE: &str = "mips.pure_compare";

pub(crate) struct State<'a> {
    pub core: &'a mut Core,
    pub status: Reg,
}

impl State<'_> {
    pub fn trap(&mut self, b: &mut Builder, rt: u8, g: Option<Value>) {
        let base = FAULT | self.core.delay_flag();
        if rt != 0 {
            let bad = g.unwrap_or_else(|| b.konst(Width::W1, 1));
            self.core.exit_if(b, bad, None, base + 32 + u32::from(rt));
            return;
        }
        let status = self.core.get(b, self.status);
        let flags = b.extract(status, 12, Width::new(5));
        for cause in [1u32, 2, 3, 4, 5, 8, 16] {
            let mask = b.konst(Width::new(5), cause.into());
            let matches = b.cmp(CmpOp::Eq, flags, mask);
            self.core.exit_if(b, matches, g, base + cause);
        }
    }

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
