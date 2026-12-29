use super::{INF, ONE, SIGN};
use crate::Inst;
use crate::lower::tx::{EXEC_LO, Res, Tx, unsupported};
use relift_gpu_nv::spirv::op;

const QUIET: u64 = 1 << 51;
const MIN_NORMAL: u64 = 1 << 52;

impl Tx {
    pub(super) fn double_input_modifiers(&mut self, bits: u32, abs: bool, neg: bool) -> u32 {
        let mut bits = bits;
        if abs {
            bits = self.opk64(op::BITWISE_AND, bits, !SIGN);
        }
        if neg {
            bits = self.opk64(op::BITWISE_XOR, bits, SIGN);
        }
        if self.half_mode & 0x40 == 0 {
            let mag = self.opk64(op::BITWISE_AND, bits, !SIGN);
            let tiny = self.testk64(op::U_LESS_THAN, mag, MIN_NORMAL);
            let sign = self.opk64(op::BITWISE_AND, bits, SIGN);
            bits = self.sel64(tiny, sign, bits);
        }
        bits
    }

    fn double_extreme_key(&mut self, bits: u32) -> u32 {
        let negative = self.testk64(op::U_GREATER_THAN_EQUAL, bits, SIGN);
        let flip = self.opk64(op::BITWISE_XOR, bits, SIGN);
        let inverse = self.opk64(op::BITWISE_XOR, bits, u64::MAX);
        self.sel64(negative, inverse, flip)
    }

    fn double_extreme(&mut self, a: u32, b: u32, max: bool) -> u32 {
        let am = self.opk64(op::BITWISE_AND, a, !SIGN);
        let bm = self.opk64(op::BITWISE_AND, b, !SIGN);
        let an = self.testk64(op::U_GREATER_THAN, am, INF);
        let bn = self.testk64(op::U_GREATER_THAN, bm, INF);
        let ak = self.double_extreme_key(a);
        let bk = self.double_extreme_key(b);
        let order = if max {
            op::U_GREATER_THAN
        } else {
            op::U_LESS_THAN
        };
        let take_a = self.test(order, ak, bk);
        let ordinary = self.sel64(take_a, a, b);
        let without_a = self.sel64(an, b, ordinary);
        let result = self.sel64(bn, a, without_a);
        if !self.ieee {
            return result;
        }
        let aq = self.opk64(op::BITWISE_OR, a, QUIET);
        let bq = self.opk64(op::BITWISE_OR, b, QUIET);
        let asig = self.testk64(op::U_LESS_THAN, am, INF | QUIET);
        let bsig = self.testk64(op::U_LESS_THAN, bm, INF | QUIET);
        let asig = self.and_b(an, asig);
        let bsig = self.and_b(bn, bsig);
        let result = self.sel64(bsig, bq, result);
        self.sel64(asig, aq, result)
    }

    pub(super) fn scale_double_output(
        &mut self,
        value: u32,
        scale: u32,
        flush_before_round: bool,
    ) -> u32 {
        let sign = self.opk64(op::BITWISE_AND, value, SIGN);
        let mag = self.opk64(op::BITWISE_AND, value, !SIGN);
        let negative = self.nz64(sign);
        let zero = self.cu64(0);
        let normal = self.cu64(MIN_NORMAL);
        let inf = self.cu64(INF);
        let max = self.cu64(INF - 1);
        let mode = (self.half_mode >> 2) & 3;
        let scaled = if scale == 3 {
            let underflow = if flush_before_round || mode == 3 {
                zero
            } else {
                let boundary = self.testk64(op::I_EQUAL, mag, 2 * MIN_NORMAL - 1);
                let carry = match mode {
                    1 => {
                        let positive = self.test(op::I_EQUAL, sign, zero);
                        self.and_b(boundary, positive)
                    }
                    2 => self.and_b(boundary, negative),
                    _ => boundary,
                };
                self.sel64(carry, normal, zero)
            };
            let below_twice_normal = self.testk64(op::U_LESS_THAN, mag, 2 * MIN_NORMAL);
            let regular = self.opk64(op::I_SUB, mag, MIN_NORMAL);
            self.sel64(below_twice_normal, underflow, regular)
        } else {
            let shifted = self.opk64(op::I_ADD, mag, u64::from(scale) * MIN_NORMAL);
            let overflow = self.testk64(op::U_GREATER_THAN_EQUAL, shifted, INF);
            let limit = match mode {
                0 => inf,
                1 => self.sel64(negative, max, inf),
                2 => self.sel64(negative, inf, max),
                _ => max,
            };
            self.sel64(overflow, limit, shifted)
        };
        let signed = self.op64(op::BITWISE_OR, scaled, sign);
        let special = self.testk64(op::U_GREATER_THAN_EQUAL, mag, INF);
        let rounded = self.sel64(special, value, signed);
        let flushed_input = self.testk64(op::U_LESS_THAN, mag, MIN_NORMAL);
        self.sel64(flushed_input, zero, rounded)
    }

    pub(super) fn clamp_double_output(&mut self, value: u32) -> u32 {
        let magnitude = self.opk64(op::BITWISE_AND, value, !SIGN);
        let nan = self.testk64(op::U_GREATER_THAN, magnitude, INF);
        let negative = self.testk64(op::U_GREATER_THAN_EQUAL, value, SIGN);
        let above_one = self.testk64(op::U_GREATER_THAN, magnitude, ONE);
        let zero = self.cu64(0);
        let one = self.cu64(ONE);
        let bounded = self.sel64(above_one, one, value);
        let clamped = self.sel64(negative, zero, bounded);
        let on_nan = if self.dx10_clamp == Some(true) {
            zero
        } else {
            value
        };
        self.sel64(nan, on_nan, clamped)
    }

    pub(in crate::lower) fn lower_double_extreme(&mut self, i: &Inst) -> Res<()> {
        let get = |name| i.field(name).unwrap_or(0);
        let (abs, neg) = (get("ABS"), get("NEG"));
        let scale = get("OMOD");
        let clamp = get("CLAMP") != 0;
        if abs | neg > 3 || get("OP_SEL") != 0 {
            return unsupported(i, "reserved FP64 extrema modifiers");
        }
        if clamp && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        let dst = self.vfield(i, "VDST")?;
        let src = [self.vfield(i, "SRC0")?, self.vfield(i, "SRC1")?];
        if self.wave64 && src.iter().any(|&code| code < 256) {
            return unsupported(i, "unverified wave64 FP64 extrema uniform source");
        }
        if dst == 255 || src.contains(&511) {
            return unsupported(i, "VGPR pair crosses register file");
        }
        let mut uniform = [None; 2];
        for (value, &code) in uniform.iter_mut().zip(&src) {
            *value = match code {
                256.. => None,
                255 => Some(self.cu64(u64::from(self.vfield(i, "LITERAL")?) << 32)),
                _ => Some(self.scode64(i, code, false)?),
            };
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let [a, b] = [0, 1].map(|n| {
                let value = uniform[n].unwrap_or_else(|| {
                    let lo = t.vreg(src[n] - 256, lane);
                    let hi = t.vreg(src[n] - 255, lane);
                    t.pair(lo, hi)
                });
                t.double_input_modifiers(value, abs & (1 << n) != 0, neg & (1 << n) != 0)
            });
            let mut bits = t.double_extreme(a, b, i.name() == "V_MAX_F64");
            if scale != 0 && !t.ieee && t.half_mode & 0x80 == 0 {
                bits = t.scale_double_output(bits, scale, false);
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
