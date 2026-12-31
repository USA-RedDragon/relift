use super::{EXEC_LO, Inst, Res, Tx, op, sampled_sdwa, unsupported};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Unary {
    Rsq,
    Sqrt,
    Trig,
}

const UNARY: [(&str, Unary); 4] = [
    ("V_RSQ_F32", Unary::Rsq),
    ("V_SQRT_F32", Unary::Sqrt),
    ("V_SIN_F32", Unary::Trig),
    ("V_COS_F32", Unary::Trig),
];

/// Some(true) requires an independently supplied ABI 3 graphics table.
pub(in crate::lower) fn table_requirement(i: &Inst) -> Option<bool> {
    let (_, kind) = UNARY.iter().find(|(name, _)| *name == i.name())?;
    (i.encoding().name == "ENC_VOP1" && matches!(i.field("SRC0"), Some(256..=511)))
        .then_some(*kind != Unary::Sqrt)
}

pub(in crate::lower) fn modified_mul(i: &Inst) -> bool {
    i.name() == "V_MUL_F32" && i.encoding().name == "VOP2_VOP_SDWA" && i.raw[1] & 0xe000 != 0
}

impl Tx {
    /// The access observer supplies the compute key; the FAST body also
    /// supplies the matching stage key. Neither may select DX10 off.
    pub(super) fn wave_result_mode(&self, i: &Inst) -> bool {
        self.wave_math.is_some()
            && i.isa == crate::Isa::Ps5
            && self.stage == crate::lower::Stage::Compute
            && self.wave64
            && self.flush
            && self.half_mode == 0xc0
            && !self.ieee
            && self.compute_sdwa_dx10_clamp == Some(true)
            && self.dx10_clamp != Some(false)
    }

    /// gfx1036, Wave64 c0, IEEE off, DX10 on. Normalize the exact 48-bit
    /// product to bit 47, then round its high 24 bits to nearest even before
    /// testing the exponent. A carry can save a tiny normal: for exponent
    /// sum 127, 2^47 - 2^22 rounds up but 2^47 - 2^23 flushes. See the
    /// authored decision vectors in tests/fast_aot_alu/mulmod.tsv.
    pub(super) fn wave_product(&mut self, a: u32, b: u32) -> u32 {
        let [a, b] = [a, b].map(|v| self.flush_bits(v));
        let [x, y] = [a, b].map(|v| self.opk(op::BITWISE_AND, v, 0x7fff_ffff));
        let [e, f] = [x, y].map(|v| self.opk(op::SHIFT_RIGHT_LOGICAL, v, 23));
        let [u, v] = [x, y].map(|bits| {
            let frac = self.opk(op::BITWISE_AND, bits, 0x007f_ffff);
            let normal = self.opk(op::BITWISE_OR, frac, 0x0080_0000);
            self.zext(normal)
        });
        let product = self.op64(op::I_MUL, u, v);
        let high = self.testk64(op::U_GREATER_THAN_EQUAL, product, 1 << 47);
        let shifted = self.opk64(op::SHIFT_LEFT_LOGICAL, product, 1);
        let normalized = self.sel64(high, product, shifted);
        let top = self.opk64(op::SHIFT_RIGHT_LOGICAL, normalized, 24);
        let odd = self.opk64(op::BITWISE_AND, top, 1);
        let bias = self.opk64(op::I_ADD, odd, 0x007f_ffff);
        let biased = self.op64(op::I_ADD, normalized, bias);
        let rounded = self.opk64(op::SHIFT_RIGHT_LOGICAL, biased, 24);
        let mantissa = self.lo(rounded);
        let carry = self.opk(op::SHIFT_RIGHT_LOGICAL, mantissa, 24);
        let fraction = self.opk(op::BITWISE_AND, mantissa, 0x007f_ffff);
        let sum = self.op(op::I_ADD, e, f);
        let adjust = self.bit(high);
        let biased = self.op(op::I_ADD, sum, adjust);
        let biased = self.op(op::I_ADD, biased, carry);
        let tiny = self.testk(op::U_LESS_THAN, biased, 128);
        let huge = self.testk(op::U_GREATER_THAN_EQUAL, biased, 382);
        let exp = self.opk(op::I_SUB, biased, 127);
        let exp = self.opk(op::SHIFT_LEFT_LOGICAL, exp, 23);
        let packed = self.op(op::BITWISE_OR, exp, fraction);
        let packed = self.selk_keep(huge, 0x7f80_0000, packed);
        let [az, bz] = [x, y].map(|v| self.testk(op::I_EQUAL, v, 0));
        let zero = self.or_b(az, bz);
        let flush = self.or_b(zero, tiny);
        let magnitude = self.selk_keep(flush, 0, packed);
        let sign = self.op(op::BITWISE_XOR, a, b);
        let sign = self.opk(op::BITWISE_AND, sign, 0x8000_0000);
        let finite = self.op(op::BITWISE_OR, sign, magnitude);
        let zero = self.cu(0);
        self.mix_special(a, b, zero, finite)
    }

    /// FAST observer and body only. RDNA 2 §6.2.3: either VCC dword is
    /// uniform data, not a mask. The ordinary SDWA path reads it through
    /// scode32 before the lane loop, recording the selected word for readiness.
    pub(in crate::lower) fn measured_mul(&mut self, i: &Inst) -> Res<()> {
        self.modified_product(i, true)
    }

    fn modified_product(&mut self, i: &Inst, allow_vcc: bool) -> Res<()> {
        if !modified_mul(i) || !sampled_sdwa::modified(i) {
            return unsupported(i, "MUL DWORD selectors, padding or source controls");
        }
        let bits = i.raw[1];
        if bits & 0x8080_0000 == 0x8080_0000 {
            return unsupported(i, "MUL two scalar sources");
        }
        for (bit, field) in [(23, "VSRC0"), (31, "VSRC1")] {
            if bits & (1 << bit) == 0 {
                continue;
            }
            match i.field(field) {
                Some(0..=105 | 128..=208 | 240..=248) => {}
                Some(106 | 107) if allow_vcc => {}
                _ => return unsupported(i, "MUL scalar source"),
            }
        }
        self.valu_inner(i, true)
    }

    pub(in crate::lower) fn wave_float(&mut self, i: &Inst, bank: bool) -> Option<Res<()>> {
        if modified_mul(i) {
            if self.compute_sdwa_dx10_clamp != Some(true) || self.dx10_clamp == Some(false) {
                return Some(unsupported(i, "MUL requires DX10_CLAMP on"));
            }
            return Some(self.modified_product(i, false));
        }
        if let Some(result) = self.wave_output(i) {
            return Some(result);
        }
        let (_, kind) = UNARY.iter().copied().find(|(name, _)| *name == i.name())?;
        let src = i.field("SRC0").unwrap_or(0);
        if table_requirement(i).is_none() {
            return Some(unsupported(i, "wave math requires plain VOP1 VGPR"));
        }
        if kind != Unary::Sqrt {
            if !bank {
                return Some(unsupported(i, "wave math requires graphics math ABI 3"));
            }
            self.gfx_trig = true;
            self.table_abi = 3;
        }
        if kind == Unary::Trig {
            return Some(self.trig_vop1(i, src));
        }
        let dst = i.field("VDST").unwrap();
        let exec = self.sreg(EXEC_LO);
        Some(self.lanes(exec, |t, lane| {
            let bits = t.vreg(src - 256, lane);
            let result = if kind == Unary::Rsq {
                t.rsq_bits(bits)
            } else {
                t.sampled_sqrt_bits(bits)
            };
            t.set_vreg(dst, lane, result);
            Ok(())
        }))
    }
}
