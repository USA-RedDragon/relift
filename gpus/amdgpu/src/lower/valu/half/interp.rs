//! RDNA 2 §§10.4.2 and 12.12, opcodes 834 and 858. On gfx1036 the
//! deltas round to binary16 before use. P2 rounds the fused sum directly
//! to binary16, not via the binary32 midpoint (see GAPS.md).

use super::{EXEC_LO, Inst, Res, Tx, unsupported};
use crate::lower::tx::STORAGE_INPUT;
use relift_gpu_nv::spirv::{glsl, op};

impl Tx {
    pub(in crate::lower) fn interpolate_half(&mut self, i: &Inst) -> Res<()> {
        if !self.combined_sampler && i.raw[1] & 63 >= 8 {
            return unsupported(i, "FP16 interpolation operands");
        }
        self.interpolate_linked_half(i)
    }

    /// PIX1 and sampled linkage carry both halves through PARAM15. The
    /// wider location changes only the per-vertex input decoration, not
    /// the center pair, addend or sampler ABI.
    pub(in crate::lower) fn interpolate_linked_half(&mut self, i: &Inst) -> Res<()> {
        let [w, z, ..] = i.raw;
        let second = i.name() == "V_INTERP_P2_F16";
        let src = z >> 18 & 511;
        let lv = i.name() == "V_INTERP_P1LV_F16";
        let ij = z >> 9 & 511;
        if self.half_mode != 0xc0 || self.ieee || self.dx10_clamp != Some(true) {
            return unsupported(
                i,
                "FP16 interpolation requires FLOAT_MODE=192 IEEE=0 DX10_CLAMP=1",
            );
        }
        if i.encoding().name != "ENC_VOP3"
            || w & 0xbf00 != 0
            || z >> 27 != 0
            || z & 63 >= 16
            || !self.combined_sampler && (lv || ij != 256 + u32::from(second))
            || ij < 256
            || !second && w & 0x4000 != 0
            || if second || lv { src < 256 } else { src != 0 }
        {
            return unsupported(i, "FP16 interpolation operands");
        }
        let dst = w & 255;
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let a = t.packed_vertex(z, 0);
            let b = t.packed_vertex(z, 1 + u32::from(second));
            let minus = t.opk(op::BITWISE_XOR, a, 0x8000);
            let one = t.cu(0x3c00);
            let args = [b, one, minus].map(|x| t.half_parts(x));
            let delta = t.half_math("V_FMA_F16", args);
            let delta = t.half_channel(delta, 0);
            let coord = t.vreg(ij - 256, lane);
            let addend = if second {
                t.vreg(src - 256, lane)
            } else if lv {
                let word = t.vreg(src - 256, lane);
                t.half_channel(word, z >> 8 & 1)
            } else {
                t.half_channel(a, 0)
            };
            let result = t.interp_fma(delta, coord, addend, second, false);
            let result = if second {
                let shift = (w >> 14 & 1) * 16;
                let old = t.vreg(dst, lane);
                let keep = t.opk(op::BITWISE_AND, old, !(0xffff << shift));
                let bits = t.opk(op::SHIFT_LEFT_LOGICAL, result, shift);
                t.op(op::BITWISE_OR, keep, bits)
            } else {
                result
            };
            t.set_vreg(dst, lane, result);
            Ok(())
        })
    }

    fn packed_vertex(&mut self, z: u32, vertex: u32) -> u32 {
        let var = self.attr_var(z & 63);
        let f = self.m.t_f32();
        let pt = self.m.t_ptr(STORAGE_INPUT, f);
        let v = self.cu(vertex);
        let c = self.cu(z >> 6 & 3);
        let ptr = self.m.emit(op::ACCESS_CHAIN, pt, &[var, v, c]);
        let value = self.m.emit(op::LOAD, f, &[ptr]);
        let bits = self.u(value);
        let half = self.opk(op::SHIFT_RIGHT_LOGICAL, bits, 16 * (z >> 8 & 1));
        self.opk(op::BITWISE_AND, half, 65535)
    }

    /// Keep a sticky bit below the exact significands. The widest product is
    /// 48 bits, so a shift dropping bits requires an exponent gap too large
    /// for cancellation to expose the discarded tail.
    fn interp_align(&mut self, value: u32, top: u32, exponent: u32) -> u32 {
        let gap = self.op(op::I_SUB, top, exponent);
        let limit = self.cu(63);
        let shift = self.ext(self.u32t, glsl::U_MIN, &[gap, limit]);
        let high = self.op64(op::SHIFT_RIGHT_LOGICAL, value, shift);
        let back = self.op64(op::SHIFT_LEFT_LOGICAL, high, shift);
        let lost = self.test(op::I_NOT_EQUAL, value, back);
        let bit = self.bit(lost);
        let sticky = self.zext(bit);
        self.op64(op::BITWISE_OR, high, sticky)
    }

    /// Binary32 inputs use mode c0 (signed flush). Place both leading
    /// bits at 60 with exponent bias 254 before alignment and addition.
    pub(in crate::lower::valu) fn interp_fma(
        &mut self,
        a: u32,
        b: u32,
        c: u32,
        half: bool,
        mix: bool,
    ) -> u32 {
        let a = if mix { self.flush_bits(a) } else { a };
        let b = self.flush_bits(b);
        let c = self.flush_bits(c);
        let zero = self.cu(0);
        let [(ma, ea), (mb, eb), (mc, ec)] = [a, b, c].map(|x| {
            let mag = self.opk(op::BITWISE_AND, x, 0x7fff_ffff);
            let e = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
            let frac = self.opk(op::BITWISE_AND, mag, 0x7fffff);
            let m = self.opk(op::BITWISE_OR, frac, 1 << 23);
            let normal = self.nz(e);
            let m = self.sel(normal, m, zero);
            (self.zext(m), e)
        });
        let product = self.op64(op::I_MUL, ma, mb);
        let product = self.opk64(op::SHIFT_LEFT_LOGICAL, product, 14);
        let add = self.opk64(op::SHIFT_LEFT_LOGICAL, mc, 37);
        let pe = self.op(op::I_ADD, ea, eb);
        let ce = self.opk(op::I_ADD, ec, 127);
        let live = self.nz64(product);
        let pe = self.sel(live, pe, zero);
        let live = self.nz64(add);
        let ce = self.sel(live, ce, zero);
        let top = self.ext(self.u32t, glsl::U_MAX, &[pe, ce]);
        let p = self.interp_align(product, top, pe);
        let q = self.interp_align(add, top, ce);
        let ps = self.op(op::BITWISE_XOR, a, b);
        let ps = self.opk(op::SHIFT_RIGHT_LOGICAL, ps, 31);
        let cs = self.opk(op::SHIFT_RIGHT_LOGICAL, c, 31);
        let same = self.test(op::I_EQUAL, ps, cs);
        let lt = self.test(op::U_LESS_THAN, p, q);
        let eq = self.test(op::I_EQUAL, p, q);
        let sign = self.sel(lt, cs, ps);
        let sign = self.sel(eq, zero, sign);
        let sign = self.sel(same, ps, sign);
        let sum = self.op64(op::I_ADD, p, q);
        let neg = self.op64(op::I_SUB, q, p);
        let pos = self.op64(op::I_SUB, p, q);
        let diff = self.sel64(lt, neg, pos);
        let mag = self.sel64(same, sum, diff);
        let result = self.interp_round(mag, top, sign, half, mix && !half);
        if mix && half {
            let finite = self.expand_half(result);
            let bits = self.mix_special(a, b, c, finite);
            return self.half_rtz(bits);
        }
        if mix {
            return self.mix_special(a, b, c, result);
        }
        let mut special = self.testk(op::I_EQUAL, ea, 255);
        for e in [eb, ec] {
            let test = self.testk(op::I_EQUAL, e, 255);
            special = self.or_b(special, test);
        }
        let f = self.fma(a, b, c);
        let fallback = if half { self.half_rtz(f) } else { f };
        self.sel(special, fallback, result)
    }

    /// Normalize to bit 62, then round from the full remainder exactly once.
    fn interp_round(&mut self, mag: u32, top: u32, sign: u32, half: bool, mix: bool) -> u32 {
        let (frac, min, limit) = if half {
            (10, 240, 0x7c00)
        } else {
            (23, 128, 0x7f80_0000)
        };
        let hi = self.hi(mag);
        let lo = self.lo(mag);
        let upper = self.nz(hi);
        let word = self.sel(upper, hi, lo);
        let count = self.clz(word);
        let adjust = self.selk(upper, 0, 32);
        let leading = self.op(op::I_ADD, count, adjust);
        let left = self.opk(op::I_SUB, leading, 1);
        let aligned = self.op64(op::SHIFT_LEFT_LOGICAL, mag, left);
        let exp = self.opk(op::I_ADD, top, 2);
        let exp = self.op(op::I_SUB, exp, left);
        let low = self.cu(min);
        let norm = self.ext(self.u32t, glsl::S_MAX, &[exp, low]);
        let extra = self.op(op::I_SUB, norm, exp);
        let shift = self.opk(op::I_ADD, extra, 62 - frac);
        let bound = self.cu(63);
        let shift = self.ext(self.u32t, glsl::U_MIN, &[shift, bound]);
        let plain = self.op64(op::SHIFT_RIGHT_LOGICAL, aligned, shift);
        let back = self.op64(op::SHIFT_LEFT_LOGICAL, plain, shift);
        let rest = self.op64(op::I_SUB, aligned, back);
        let odd = self.opk64(op::BITWISE_AND, plain, 1);
        let rest = self.op64(op::I_ADD, rest, odd);
        let bit = self.opk(op::I_SUB, shift, 1);
        let one = self.cu64(1);
        let midpoint = self.op64(op::SHIFT_LEFT_LOGICAL, one, bit);
        let above = self.test(op::U_GREATER_THAN, rest, midpoint);
        let up = self.bit(above);
        let plain = self.lo(plain);
        let rounded = self.op(op::I_ADD, plain, up);
        let high = self.opk(op::I_SUB, norm, min);
        let high = self.opk(op::SHIFT_LEFT_LOGICAL, high, frac);
        let sum = self.op(op::I_ADD, high, rounded);
        let limit = self.cu(limit);
        let bits = self.ext(self.u32t, glsl::U_MIN, &[sum, limit]);
        let threshold = if mix { min } else { min - frac - 1 };
        let tiny = self.testk(op::S_LESS_THAN, exp, threshold);
        let zero = self.cu(0);
        let bits = self.sel(tiny, zero, bits);
        let nonzero = self.nz64(mag);
        let bits = self.sel(nonzero, bits, zero);
        let bits = if half { bits } else { self.flush_bits(bits) };
        let sign = self.opk(op::SHIFT_LEFT_LOGICAL, sign, if half { 15 } else { 31 });
        self.op(op::BITWISE_OR, bits, sign)
    }
}
