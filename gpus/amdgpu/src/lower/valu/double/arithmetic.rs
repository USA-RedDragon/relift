use super::{INF, ONE, SIGN};
use crate::Inst;
use crate::lower::Stage;
use crate::lower::tx::{EXEC_LO, Res, Tx, unsupported};
use relift_gpu_nv::spirv::op;
use relift_gpu_softfloat::{Builder, FiniteFma, fma64_finite_with_ftz};

#[derive(Clone, Copy)]
pub(in crate::lower) enum Op {
    Fused,
    Add,
    Mul,
}

impl Op {
    pub(in crate::lower) fn decode(i: &Inst) -> Option<Self> {
        if i.isa != crate::Isa::Ps5 || i.encoding().name != "ENC_VOP3" {
            return None;
        }
        match i.op().opcode {
            332 => Some(Self::Fused),
            356 => Some(Self::Add),
            357 => Some(Self::Mul),
            _ => None,
        }
    }
}

impl Tx {
    fn double_arithmetic(&mut self, a: u32, b: u32, c: u32) -> u32 {
        let mode = match (self.half_mode >> 2) & 3 {
            1 => 2,
            2 => 1,
            n => n,
        };
        let flush = self.half_mode & 0x80 == 0;
        let FiniteFma {
            bits,
            product_sign,
            addend_sign,
            a_zero,
            b_zero,
        } = fma64_finite_with_ftz(self, a, b, c, u32::from(mode), flush);
        let [am, bm, cm] = [a, b, c].map(|v| self.opk64(op::BITWISE_AND, v, !SIGN));
        let [an, bn, cn] = [am, bm, cm].map(|v| self.testk64(op::U_GREATER_THAN, v, INF));
        let [ai, bi, ci] = [am, bm, cm].map(|v| self.testk64(op::I_EQUAL, v, INF));
        let invalid_a = self.and_b(ai, b_zero);
        let invalid_b = self.and_b(bi, a_zero);
        let invalid_product = self.or_b(invalid_a, invalid_b);
        let either_infinite = self.or_b(ai, bi);
        let product_nan = self.or_b(an, bn);
        let product_is_number = self.not_b(product_nan);
        let product_infinite = self.and_b(either_infinite, product_is_number);
        let negative = self.cu64(SIGN | INF);
        let positive = self.cu64(INF);
        let infinity = self.sel64(product_sign, negative, positive);
        let value = self.sel64(ci, c, bits);
        let value = self.sel64(product_infinite, infinity, value);
        let both_infinite = self.and_b(product_infinite, ci);
        let opposite = self.m.emit(
            op::LOGICAL_NOT_EQUAL,
            self.boolt,
            &[product_sign, addend_sign],
        );
        let invalid_sum = self.and_b(both_infinite, opposite);
        let invalid = self.or_b(invalid_product, invalid_sum);
        let [a, b, c] = if self.ieee {
            [a, b, c].map(|v| self.opk64(op::BITWISE_OR, v, 1 << 51))
        } else {
            [a, b, c]
        };
        let value = self.sel64(cn, c, value);
        let value = self.sel64(bn, b, value);
        let value = self.sel64(an, a, value);
        let indefinite = self.cu64(0xfff8_0000_0000_0000);
        self.sel64(invalid, indefinite, value)
    }

    pub(in crate::lower) fn lower_double_arithmetic(
        &mut self,
        i: &Inst,
        arithmetic: Op,
    ) -> Res<()> {
        if self.stage != Stage::Compute {
            return unsupported(i, "unverified FP64 arithmetic graphics stage");
        }
        let get = |field| i.field(field).unwrap_or(0);
        let (abs, neg) = (get("ABS"), get("NEG"));
        let scale = get("OMOD");
        let clamp = get("CLAMP") != 0;
        let count = if matches!(arithmetic, Op::Fused) {
            3
        } else {
            2
        };
        if (abs | neg) >= 1 << count || get("OP_SEL") != 0 {
            return unsupported(i, "reserved FP64 arithmetic modifiers");
        }
        if clamp && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        let dst = self.vfield(i, "VDST")?;
        let mut sources = [0; 3];
        for (index, field) in ["SRC0", "SRC1", "SRC2"].into_iter().take(count).enumerate() {
            sources[index] = self.vfield(i, field)?;
        }
        if dst == 255 || sources[..count].contains(&511) {
            return unsupported(i, "VGPR pair crosses register file");
        }
        if sources[..count].iter().any(|&code| code < 256) {
            return unsupported(i, "unverified FP64 arithmetic uniform source");
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let mut read = |index: usize| {
                let code = sources[index];
                let lo = t.vreg(code - 256, lane);
                let hi = t.vreg(code - 255, lane);
                let bits = t.pair(lo, hi);
                let bit = 1 << index;
                t.double_input_modifiers(bits, abs & bit != 0, neg & bit != 0)
            };
            let a = read(0);
            let b = read(1);
            let (b, c) = match arithmetic {
                Op::Fused => (b, read(2)),
                Op::Add => (t.cu64(ONE), b),
                Op::Mul => {
                    let xor = t.op64(op::BITWISE_XOR, a, b);
                    (b, t.opk64(op::BITWISE_AND, xor, SIGN))
                }
            };
            let mut bits = t.double_arithmetic(a, b, c);
            if scale != 0 && !t.ieee && t.half_mode & 0x80 == 0 {
                bits = t.scale_double_output(bits, scale, true);
            }
            if clamp {
                bits = t.clamp_double_output(bits);
            }
            let lo = t.lo(bits);
            let hi = t.hi(bits);
            t.set_vreg(dst, lane, lo);
            t.set_vreg(dst + 1, lane, hi);
            Ok(())
        })
    }
}

impl Builder for Tx {
    fn u32t(&mut self) -> u32 {
        self.u32t
    }
    fn i32t(&mut self) -> u32 {
        self.i32t
    }
    fn u64t(&mut self) -> u32 {
        self.u64t
    }
    fn boolt(&mut self) -> u32 {
        self.boolt
    }
    fn c_u32(&mut self, value: u32) -> u32 {
        self.cu(value)
    }
    fn c_i32(&mut self, value: i32) -> u32 {
        self.m.c_i32(value)
    }
    fn c_u64(&mut self, value: u64) -> u32 {
        self.cu64(value)
    }
    fn c_bool(&mut self, value: bool) -> u32 {
        self.m.c_bool(value)
    }
    fn emit(&mut self, opcode: u16, ty: u32, operands: &[u32]) -> u32 {
        self.m.emit(opcode, ty, operands)
    }
    fn ext(&mut self, ty: u32, opcode: u32, operands: &[u32]) -> u32 {
        Tx::ext(self, ty, opcode, operands)
    }
}
