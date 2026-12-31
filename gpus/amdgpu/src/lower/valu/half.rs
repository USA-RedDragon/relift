//! RDNA 2 binary16 arithmetic, independently of host float controls.

pub(in crate::lower) mod convert;
mod interp;
mod packed;
pub(super) mod wave;

pub(in crate::lower) use packed::accepts as packed_half;

use super::{Arg, EXEC_LO, Inst, Res, Subword, Tx, unsupported};
use relift_gpu_nv::spirv::{glsl, op};

const INF: u32 = 0x7c00;
const SIGN: u32 = 0x8000;

pub(in crate::lower) fn accepts(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && matches!(
            (i.encoding().name, i.op().opcode),
            (
                "ENC_VOP3" | "VOP3_INST_LITERAL",
                306..=310 | 313 | 314 | 843 | 849 | 852 | 855
            ) | ("VOP2_INST_LITERAL", 55 | 56)
        )
}

#[derive(Clone, Copy)]
struct Half {
    bits: u32,
    mag: u32,
    sign: u32,
    nan: u32,
    inf: u32,
}

impl Tx {
    fn half_parts(&mut self, bits: u32) -> Half {
        let sign = self.opk(op::BITWISE_AND, bits, SIGN);
        let mut mag = self.opk(op::BITWISE_AND, bits, SIGN - 1);
        if self.half_mode & 64 == 0 {
            let tiny = self.testk(op::U_LESS_THAN, mag, 1024);
            let zero = self.cu(0);
            mag = self.sel(tiny, zero, mag);
        }
        Half {
            bits: self.op(op::BITWISE_OR, mag, sign),
            mag,
            sign,
            nan: self.testk(op::U_GREATER_THAN, mag, INF),
            inf: self.testk(op::I_EQUAL, mag, INF),
        }
    }

    fn half_int(&mut self, a: Half) -> (u32, u32) {
        let e = self.opk(op::SHIFT_RIGHT_LOGICAL, a.mag, 10);
        let normal = self.nz(e);
        let frac = self.opk(op::BITWISE_AND, a.mag, 1023);
        let hidden = self.selk(normal, 1024, 0);
        let m = self.op(op::BITWISE_OR, frac, hidden);
        let one = self.cu(1);
        let e = self.ext(self.u32t, glsl::U_MAX, &[e, one]);
        (m, self.opk(op::I_SUB, e, 1))
    }

    /// In units of 2^-44 the addend is exact. A product has at most
    /// four extra low bits; jam them before signed addition. Even the
    /// smallest nonzero addend is a multiple of 2^20, so cancellation
    /// into a rounding boundary preserves the side of that boundary.
    /// Above shift 44 both inputs are normal and even opposite maximal
    /// addends cannot bring the result back into binary16 range.
    fn half_sum(&mut self, a: Half, b: Half, c: Half, mul: bool) -> (u32, u32) {
        let (am, ae) = self.half_int(a);
        let (bm, be) = self.half_int(b);
        let (cm, ce) = self.half_int(c);
        let ab = self.op(op::I_MUL, am, bm);
        let exp = self.op(op::I_ADD, ae, be);
        let limit = self.cu(44);
        let top = self.ext(self.u32t, glsl::U_MIN, &[exp, limit]);
        let four = self.cu(4);
        let left = self.ext(self.u32t, glsl::U_MAX, &[top, four]);
        let left = self.opk(op::I_SUB, left, 4);
        let small = self.ext(self.u32t, glsl::U_MIN, &[exp, four]);
        let right = self.op(op::I_SUB, four, small);
        let base = self.op(op::SHIFT_RIGHT_LOGICAL, ab, right);
        let restored = self.op(op::SHIFT_LEFT_LOGICAL, base, right);
        let tail = self.test(op::I_NOT_EQUAL, ab, restored);
        let sticky = self.selk(tail, 1, 0);
        let jammed = self.op(op::BITWISE_OR, base, sticky);
        let wide = self.zext(jammed);
        let product = self.op64(op::SHIFT_LEFT_LOGICAL, wide, left);
        let ce = self.opk(op::I_ADD, ce, 20);
        let wide = self.zext(cm);
        let addend = self.op64(op::SHIFT_LEFT_LOGICAL, wide, ce);
        let ps = self.op(op::BITWISE_XOR, a.sign, b.sign);
        if mul {
            return (product, ps);
        }
        let same = self.test(op::I_EQUAL, ps, c.sign);
        let lt = self.test(op::U_LESS_THAN, product, addend);
        let neg = self.op64(op::I_SUB, addend, product);
        let pos = self.op64(op::I_SUB, product, addend);
        let diff = self.sel64(lt, neg, pos);
        let sum = self.op64(op::I_ADD, product, addend);
        let sign = self.sel(lt, c.sign, ps);
        let equal = self.test(op::I_EQUAL, product, addend);
        let zero_sign = self.cu(if self.half_mode & 12 == 8 { SIGN } else { 0 });
        let sign = self.sel(equal, zero_sign, sign);
        (self.sel64(same, sum, diff), self.sel(same, ps, sign))
    }

    fn round_sum(&mut self, mag: u32, sign: u32) -> u32 {
        let hi = self.hi(mag);
        let lo = self.lo(mag);
        let upper = self.nz(hi);
        let word = self.sel(upper, hi, lo);
        let leading = self.clz(word);
        let top = self.selk(upper, 63, 31);
        let bit = self.op(op::I_SUB, top, leading);
        let nz = self.nz64(mag);
        let zero = self.cu(0);
        let bit = self.sel(nz, bit, zero);
        let min = self.cu(if self.half_mode & 128 == 0 { 29 } else { 30 });
        let normal = self.ext(self.u32t, glsl::U_MAX, &[bit, min]);
        let shift = self.opk(op::I_SUB, normal, 10);
        let base = self.op64(op::SHIFT_RIGHT_LOGICAL, mag, shift);
        let plain = self.lo(base);
        let restored = self.op64(op::SHIFT_LEFT_LOGICAL, base, shift);
        let rest = self.op64(op::I_SUB, mag, restored);
        let mode = self.half_mode >> 2 & 3;
        let negative = self.nz(sign);
        let up = match mode {
            0 => {
                let half_bit = self.opk(op::I_SUB, shift, 1);
                let one = self.cu64(1);
                let half = self.op64(op::SHIFT_LEFT_LOGICAL, one, half_bit);
                let odd = self.opk(op::BITWISE_AND, plain, 1);
                let odd = self.zext(odd);
                let tie = self.op64(op::I_ADD, rest, odd);
                let up = self.test(op::U_GREATER_THAN, tie, half);
                self.selk(up, 1, 0)
            }
            3 => self.cu(0),
            _ => {
                let nz = self.nz64(rest);
                let toward = if mode == 1 {
                    self.not_b(negative)
                } else {
                    negative
                };
                let up = self.and_b(nz, toward);
                self.selk(up, 1, 0)
            }
        };
        let exponent = self.opk(op::I_SUB, normal, 30);
        let high = self.opk(op::SHIFT_LEFT_LOGICAL, exponent, 10);
        let rounded = self.op(op::I_ADD, plain, up);
        let sum = self.op(op::I_ADD, high, rounded);
        let limit = match mode {
            0 => self.cu(INF),
            1 => self.selk(negative, INF - 1, INF),
            2 => self.selk(negative, INF, INF - 1),
            _ => self.cu(INF - 1),
        };
        let mut bounded = self.ext(self.u32t, glsl::U_MIN, &[sum, limit]);
        if self.half_mode & 128 == 0 {
            let below = self.testk(op::U_LESS_THAN, bit, 30);
            let last = self.testk(op::I_EQUAL, bit, 29);
            let carry = self.testk(op::I_EQUAL, rounded, 2048);
            let keep = self.and_b(last, carry);
            let early = self.selk(keep, 1024, 0);
            bounded = self.sel(below, early, bounded);
        }
        self.op(op::BITWISE_OR, sign, bounded)
    }

    fn half_order(&mut self, a: Half, b: Half, max: bool) -> Half {
        let [x, y] = [a, b].map(|v| {
            let negative = self.nz(v.sign);
            let flip = self.selk(negative, 0xffff, SIGN);
            self.op(op::BITWISE_XOR, v.bits, flip)
        });
        let less = self.test(op::U_LESS_THAN, x, y);
        let (lo, hi) = if max { (b, a) } else { (a, b) };
        let result = self.sel(less, lo.bits, hi.bits);
        let result = self.sel(a.nan, b.bits, result);
        let mut result = self.sel(b.nan, a.bits, result);
        if self.ieee {
            for v in [b, a] {
                let low = self.testk(op::U_LESS_THAN, v.mag, 0x7e00);
                let signaling = self.and_b(v.nan, low);
                let quiet = self.opk(op::BITWISE_OR, v.bits, 512);
                result = self.sel(signaling, quiet, result);
            }
        }
        self.half_parts(result)
    }

    fn half_extrema(&mut self, name: &str, [a, b, c]: [Half; 3]) -> u32 {
        let max = name.starts_with("V_MAX");
        let ab = self.half_order(a, b, max);
        if matches!(name, "V_MIN_F16" | "V_MAX_F16") {
            return ab.bits;
        }
        let extreme = self.half_order(ab, c, max);
        if name != "V_MED3_F16" {
            return extreme.bits;
        }
        let hi = self.half_order(a, b, true);
        let mid = self.half_order(hi, c, false);
        let median = self.half_order(mid, ab, true);
        let nan = self.or_b(a.nan, b.nan);
        let nan = self.or_b(nan, c.nan);
        self.sel(nan, extreme.bits, median.bits)
    }

    fn half_math(&mut self, name: &str, [a, b, c]: [Half; 3]) -> u32 {
        let mul = name == "V_MUL_F16";
        let (mag, sign) = self.half_sum(a, b, c, mul);
        let mut r = self.round_sum(mag, sign);
        let ps = self.op(op::BITWISE_XOR, a.sign, b.sign);
        let inf = self.opk(op::BITWISE_OR, ps, INF);
        let huge = self.or_b(a.inf, b.inf);
        let x = self.testk(op::I_EQUAL, a.mag, 0);
        let y = self.testk(op::I_EQUAL, b.mag, 0);
        let zero = self.or_b(x, y);
        let mut invalid = self.and_b(huge, zero);
        if !mul {
            r = self.sel(c.inf, c.bits, r);
            let opposite = self.test(op::I_NOT_EQUAL, ps, c.sign);
            let both = self.and_b(huge, c.inf);
            let indeterminate = self.and_b(opposite, both);
            invalid = self.or_b(invalid, indeterminate);
        }
        r = self.sel(huge, inf, r);
        let nan = self.cu(0xfe00);
        let q = if self.ieee {
            self.opk(op::BITWISE_OR, c.bits, 512)
        } else {
            c.bits
        };
        r = self.sel(c.nan, q, r);
        r = self.sel(invalid, nan, r);
        for v in [b, a] {
            let q = if self.ieee {
                self.opk(op::BITWISE_OR, v.bits, 512)
            } else {
                v.bits
            };
            r = self.sel(v.nan, q, r);
        }
        r
    }

    fn half_output(&mut self, result: u32, scale: u32, clamp: bool) -> u32 {
        let mut v = result;
        if self.half_mode & 128 == 0 {
            let mag = self.opk(op::BITWISE_AND, result, 0x7fff);
            let sign = self.opk(op::BITWISE_AND, result, SIGN);

            if !self.ieee && scale != 0 {
                let negative = self.nz(sign);
                let limit = match self.half_mode >> 2 & 3 {
                    0 => self.cu(INF),
                    1 => self.selk(negative, INF - 1, INF),
                    2 => self.selk(negative, INF, INF - 1),
                    _ => self.cu(INF - 1),
                };
                let delta = if scale == 3 {
                    0u32.wrapping_sub(1024)
                } else {
                    scale << 10
                };
                let adjusted = self.opk(op::I_ADD, mag, delta);
                let limited = self.ext(self.u32t, glsl::U_MIN, &[adjusted, limit]);
                let signed = self.op(op::BITWISE_OR, sign, limited);
                let special = self.testk(op::U_GREATER_THAN_EQUAL, mag, INF);
                let scaled = self.sel(special, v, signed);
                let small = self.testk(op::U_LESS_THAN, mag, if scale == 3 { 2048 } else { 1024 });
                let zero = self.cu(0);
                let tiny = self.testk(op::U_LESS_THAN, mag, 1024);
                let flushed = self.sel(tiny, zero, sign);
                v = self.sel(small, flushed, scaled);
            }
        }
        self.modify_integral_half(v, 0, clamp)
    }

    /// RDNA 2 §12.7 op 57, with the same two-NaN precedence as the
    /// measured VOP3 MAX. No architectural value is assigned to bits 31:16.
    pub(super) fn compact_max(&mut self, i: &Inst, dst: u32, sdwa: bool) -> Res<()> {
        let select = Subword::new(i, 4)?;
        let arg = |src| Arg {
            src,
            select,
            sext: false,
            abs: false,
            neg: false,
        };
        let [a, b] = if sdwa && i.field("S0") == Some(1) {
            let mut source = |field| {
                let code = self.vfield(i, field)?;
                if !matches!(code, 0..=107 | 128..=208 | 240..=248) {
                    return unsupported(i, "MAX half scalar source");
                }
                self.half_source(i, code).map(arg)
            };
            [source("VSRC0")?, source("VSRC1")?]
        } else {
            let a = if sdwa {
                super::Src::Vgpr(self.vfield(i, "VSRC0")?)
            } else {
                self.half_source(i, self.vfield(i, "SRC0")?)?
            };
            [arg(a), arg(super::Src::Vgpr(self.vfield(i, "VSRC1")?))]
        };
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let [x, y] = [a, b].map(|input| {
                let bits = t.arg(input, lane);
                t.half_parts(bits)
            });
            let result = t.half_order(x, y, true);
            let low = t.half_output(result.bits, 0, sdwa);
            t.set_vreg(dst, lane, low);
            Ok(())
        })
    }

    pub(super) fn arithmetic_half(&mut self, i: &Inst) -> Res<()> {
        let get = |f| i.field(f).unwrap_or(0);
        let sel = if i.op().opcode >= 843 {
            get("OP_SEL")
        } else {
            0
        };
        let clamp = get("CLAMP") != 0;
        let scale = get("OMOD");
        let dst = self.vfield(i, "VDST")?;
        let name = i.name();
        let count = if i.op().opcode >= 843 { 3 } else { 2 };
        let abs = get("ABS");
        let neg = get("NEG");
        if clamp && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        if (abs | neg | (sel & 7)) >> count != 0 {
            return unsupported(i, "reserved half modifiers");
        }
        let target = Subword::new(i, 4 + (sel >> 3))?;
        let mut args = Vec::new();
        for (k, field) in ["SRC0", "SRC1", "SRC2"].iter().enumerate().take(count) {
            let code = if k == 1 && i.op().opcode < 256 {
                256 + self.vfield(i, "VSRC1")?
            } else {
                self.vfield(i, field)?
            };
            args.push(Arg {
                src: self.half_source(i, code)?,
                select: Subword::new(i, 4 + (sel >> k & 1))?,
                sext: false,
                abs: false,
                neg: false,
            });
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let zero = t.cu(0);
            let mut v = [zero; 3];
            for (k, arg) in args.iter().enumerate() {
                let raw = t.arg(*arg, lane);
                let mag = t.opk(op::BITWISE_AND, raw, !((abs >> k & 1) << 15));
                v[k] = t.opk(op::BITWISE_XOR, mag, (neg >> k & 1) << 15);
            }
            match name {
                "V_FMAC_F16" => {
                    let old = t.vreg(dst, lane);
                    v[2] = target.extract(t, old, false);
                }
                "V_FMAMK_F16" | "V_FMAAK_F16" => {
                    v[2] = t.cu(i.raw[1] & 0xffff);
                    if name == "V_FMAMK_F16" {
                        v.swap(1, 2);
                    }
                }
                "V_ADD_F16" | "V_SUB_F16" | "V_SUBREV_F16" => {
                    if name == "V_SUBREV_F16" {
                        v[0] = t.opk(op::BITWISE_XOR, v[0], SIGN);
                    }
                    v[2] = if name == "V_SUB_F16" {
                        t.opk(op::BITWISE_XOR, v[1], SIGN)
                    } else {
                        v[1]
                    };
                    v[1] = t.cu(0x3c00);
                }
                _ => {}
            }
            let parts = v.map(|x| t.half_parts(x));
            let result = if name.starts_with("V_M") && name != "V_MUL_F16" {
                t.half_extrema(name, parts)
            } else {
                t.half_math(name, parts)
            };
            let result = t.half_output(result, scale, clamp);
            target.store(t, dst, lane, result, 2);
            Ok(())
        })
    }
}
