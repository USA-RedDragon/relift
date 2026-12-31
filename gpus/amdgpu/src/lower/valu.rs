//! Vector ALU instructions on 32-bit integers and floats (VOP1, VOP2,
//! VOPC and VOP3, including the VOP3B carry forms), one lane at a time
//! under EXEC.

pub(super) mod compare;
mod compare_alias;
pub(super) use compare_alias::{depth_gt_zero, discard_ge_low};
mod cos;
mod cube;
pub(super) use cube::Cube;
pub(super) mod double;
mod fract;
pub(super) mod half;
pub(super) mod mix;
mod rsq;
pub(super) mod sampled_sdwa;
mod sqrt;
mod trig;
pub(super) mod wave_half;
mod wave_integer;
pub(super) mod wave_math;
pub(super) mod wave_output;

use super::salu::cmp_op;
use super::tx::{EXEC_LO, NULL, Res, Tx, VCC_LO, unsupported};
use crate::Inst;
use relift_gpu_nv::spirv::{glsl, op};

pub(super) fn half_round(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        && matches!(i.op().opcode, 475..=478)
}

/// Where a vector instruction's source comes from.
#[derive(Clone, Copy)]
enum Src {
    /// The same value for every lane.
    Uniform(u32),
    /// A VGPR, read per lane.
    Vgpr(u32),
    Pair(u32),
}

/// One source with its float modifiers.
#[derive(Clone, Copy)]
struct Arg {
    src: Src,
    select: Subword,
    sext: bool,
    abs: bool,
    neg: bool,
}

/// RDNA 1 §§13.3.7–8, tables 85–86. Selection precedes source modifiers.
#[derive(Clone, Copy)]
pub(super) struct Subword {
    pub(super) shift: u32,
    pub(super) width: u32,
}

impl Subword {
    /// RDNA 2 §§6.8, 12.7, 13.3.7–8: even VOP2 carry uses Table 88
    /// for VDST, not the decoder's overlapping SDST and SD labels.
    /// Table 89 applies only to VOPC. Carry-out goes to VCC.
    pub(super) fn sdwa_destination(i: &Inst, checked: bool) -> Result<(Self, u32), &'static str> {
        let bits = i.raw[1];
        let dst = Self::new(i, bits >> 8 & 7).map_err(|_| {
            if checked {
                "sdwaSelector"
            } else {
                "reserved SDWA selector"
            }
        })?;
        let unused = bits >> 11 & 3;
        if unused == 3 {
            return Err(if checked {
                "sdwaUnused"
            } else {
                "reserved SDWA destination or CLAMP/OMOD"
            });
        }
        if checked && i.encoding().name == "VOP2_VOP_SDWA_SDST_ENC" && bits & 0xe000 != 0 {
            return Err("sdwaCarryModifier");
        }
        Ok((dst, unused))
    }

    pub(super) fn written_bytes(self, unused: u32) -> u8 {
        if unused == 2 {
            ((1 << (self.width / 8)) - 1) << (self.shift / 8)
        } else {
            15
        }
    }

    pub(super) fn new(i: &Inst, sel: u32) -> Res<Self> {
        let (shift, width) = match sel {
            0..=3 => (sel * 8, 8),
            4..=5 => ((sel - 4) * 16, 16),
            6 => (0, 32),
            _ => return unsupported(i, "reserved SDWA selector"),
        };
        Ok(Self { shift, width })
    }
    fn extract(self, t: &mut Tx, value: u32, signed: bool) -> u32 {
        if self.width == 32 {
            return value;
        }
        let v = t.opk(op::SHIFT_LEFT_LOGICAL, value, 32 - self.width - self.shift);
        t.opk(
            if signed {
                op::SHIFT_RIGHT_ARITHMETIC
            } else {
                op::SHIFT_RIGHT_LOGICAL
            },
            v,
            32 - self.width,
        )
    }
    fn store(self, t: &mut Tx, d: u32, lane: u32, value: u32, unused: u32) {
        if self.width == 32 {
            t.set_vreg(d, lane, value);
            return;
        }
        let mask = u32::MAX >> (32 - self.width);
        let part = Self { shift: 0, ..self }.extract(t, value, unused == 1);
        let mut result = t.opk(op::SHIFT_LEFT_LOGICAL, part, self.shift);
        if unused == 2 {
            let old = t.vreg(d, lane);
            let kept = t.opk(op::BITWISE_AND, old, !(mask << self.shift));
            result = t.op(op::BITWISE_OR, result, kept);
        }
        t.set_vreg(d, lane, result);
    }
}

/// What a vector instruction writes besides a VGPR.
enum Out {
    Value,
    /// A lane mask: VCC_LO, an SGPR or EXEC_LO.
    Mask(u32),
    /// A VGPR and a carry mask.
    Carry(u32),
}

pub(super) fn depth_lt_alias(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.encoding().name == "ENC_VOPC"
        && i.name() == "V_CMP_LT_F32"
        && matches!(i.field("SRC0"), Some(106 | 107))
}

/// AMD RDNA 2 §6.2.4 calls first-pass scalar overlap unpredictable.
/// gfx1036 measured the original source for both passes; gfx1013 unverified.
/// Uniform operands are read before the lane loop publishes either mask word.
fn measured_alias(i: &Inst, d: u32, inputs: &[u32], args: &[Arg]) -> bool {
    if d > VCC_LO
        || args.len() != 2
        || args
            .iter()
            .any(|a| a.select.width != 32 || a.sext || a.abs || a.neg)
        || ["OP_SEL", "CLAMP", "OMOD"]
            .iter()
            .any(|f| i.field(f).unwrap_or(0) != 0)
    {
        return false;
    }
    let enc = i.encoding().name;
    if args.iter().all(|a| matches!(a.src, Src::Uniform(_))) {
        return match (enc, i.name(), inputs) {
            ("ENC_VOP3", "V_CMP_GE_U64", [a, _, b, _]) => {
                d == VCC_LO && *b == d && *a < VCC_LO && a.is_multiple_of(2)
            }
            ("ENC_VOP3", "V_CMP_LE_U64", [a, _, b, _]) => {
                d < VCC_LO && *a == d && *b < VCC_LO && *b != d && b.is_multiple_of(2)
            }
            ("VOPC_VOP_SDWA_SDST_ENC", "V_CMP_LE_F32", [a, b]) => {
                d < VCC_LO && *a == d + 1 && *b < VCC_LO && *b != d && a != b
            }
            _ => false,
        };
    }
    let pair = matches!(
        i.name(),
        "V_CMP_LT_U64" | "V_CMP_GE_U64" | "V_CMP_GT_U64" | "V_CMP_LE_U64"
    );
    if pair {
        return matches!(enc, "ENC_VOPC" | "ENC_VOP3")
            && inputs == [d, d + 1]
            && args.iter().any(|a| matches!(a.src, Src::Pair(_)));
    }
    args.iter().any(|a| matches!(a.src, Src::Vgpr(_))) && measured_word_alias(i, d, inputs)
}

pub(super) fn measured_word_alias(i: &Inst, d: u32, inputs: &[u32]) -> bool {
    if !matches!(inputs, [s] if *s == d || *s == d + 1) {
        return false;
    }
    let enc = i.encoding().name;
    match i.name() {
        "V_CMP_LT_U32" | "V_CMP_GE_U32" | "V_CMP_EQ_U32" | "V_CMP_NE_U32" | "V_CMP_GT_U32"
        | "V_CMP_LE_U32" | "V_CMP_LE_I32" | "V_CMP_LE_F32" | "V_CMP_NEQ_F32" => {
            matches!(enc, "ENC_VOPC" | "ENC_VOP3" | "VOPC_VOP_SDWA_SDST_ENC")
        }
        "V_ADD_CO_U32" | "V_SUBREV_CO_U32" => enc == "VOP3_SDST_ENC",
        _ => false,
    }
}

/// gfx1036 read the old VCC_LO for both passes, separately measured for
/// implicit and explicit VCC. This is an inference for PS5, not an ISA rule.
pub(super) fn sampled_sdwa_alias(i: &Inst, dst: u32, wide: bool) -> Result<(), &'static str> {
    let [w, z, ..] = i.raw;
    if !wide {
        return Err("Wave32");
    }
    if i.isa != crate::Isa::Ps5 || i.encoding().name != "VOPC_VOP_SDWA_SDST_ENC" {
        return Err("encoding");
    }
    if i.name() != "V_CMP_NEQ_F32" {
        return Err("opcode");
    }
    if dst != VCC_LO || !matches!(z & 0xff00, 0 | 0xea00) {
        return Err("destination");
    }
    if z >> 16 != 0x8686 {
        return Err("SDWA selectors or modifiers");
    }
    if !matches!(z & 255, 128..=208 | 240..=248) {
        return Err("non-inline SRC0");
    }
    match w >> 9 & 255 {
        VCC_LO => Ok(()),
        107 => Err("VCC_HI"),
        _ => Err("other SRC1"),
    }
}

pub(super) fn sampled_compare_alias(i: &Inst, dst: u32, words: &[u32]) -> bool {
    let &[src, 256..=511] = words else {
        return false;
    };
    if i.isa != crate::Isa::Ps5 || !measured_word_alias(i, dst, &[src]) {
        return false;
    }
    match i.encoding().name {
        "ENC_VOPC" => dst == VCC_LO,
        "ENC_VOP3" => dst < VCC_LO && i.raw[0] & 0xff00 == 0 && i.raw[1] >> 27 == 0,
        "VOPC_VOP_SDWA_SDST_ENC" => dst < VCC_LO && i.raw[1] & 0xffff_8000 == 0x0686_8000,
        _ => false,
    }
}

/// Measured on gfx1036 with both wave64 EXEC halves active.
fn ps5_sdwa_vcc_alias(i: &Inst, d: u32, inputs: &[u32]) -> bool {
    if i.isa != crate::Isa::Ps5
        || d != VCC_LO
        || i.encoding().name != "VOPC_VOP_SDWA_SDST_ENC"
        || i.raw[1] & 0xffff_ff00 != 0x8686_0000
    {
        return false;
    }
    match (i.name(), inputs) {
        ("V_CMP_NEQ_F32", [VCC_LO, rhs]) => *rhs < VCC_LO,
        ("V_CMP_LE_F32", [lhs, rhs]) => *lhs < VCC_LO && *rhs == VCC_LO + 1,
        ("V_CMP_GE_F32", [lhs, VCC_LO]) => *lhs < VCC_LO,
        _ => false,
    }
}

pub(super) fn sampled_float_ternary(i: &Inst) -> bool {
    matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        && matches!(i.op().opcode, 321 | 331 | 337 | 340 | 343)
}

/// RDNA §§6.2.1–2 and 12.12: NEG affects the two multiplicands, not
/// the implicit accumulator. CLAMP acts on the rounded, flushed MAC result.
pub(super) fn sampled_negated_mac(i: &Inst) -> bool {
    let [w, z, ..] = i.raw;
    i.isa == crate::Isa::Ps5
        && i.encoding().name == "ENC_VOP3"
        && i.op().opcode == 287
        && w & 0xff00 == 0x8000
        && z & 0x1ffc_0000 == 0
        && matches!(z >> 29, 1..=3)
}

pub(super) fn pixel_eq_alias(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.encoding().name == "VOPC_VOP_SDWA_SDST_ENC"
        && i.name() == "V_CMP_EQ_F32"
        && i.raw[1] == 0x8686_006a
        && i.field("VSRC1").is_some_and(|r| r < VCC_LO)
}

const QUIET: u32 = 0x40_0000;

impl Tx {
    /// AMD RDNA §12.12 specifies flushing for MAD. Mesa d31140da86c6
    /// aco_ir.h:140 extends it to MAC and both literal variants. Preserve sign.
    pub(super) fn flush_bits(&mut self, bits: u32) -> u32 {
        if let Some(call) = self.outline(crate::lower::tx::projected::Exact::Flush, bits) {
            return call;
        }
        let exponent = self.opk(op::BITWISE_AND, bits, 0x7f800000);
        let tiny = self.testk(op::I_EQUAL, exponent, 0);
        let sign = self.opk(op::BITWISE_AND, bits, 0x80000000);
        self.sel(tiny, sign, bits)
    }

    /// Output CLAMP to 0..1. DX10_CLAMP turns NaN into zero, otherwise it stays NaN.
    fn unit_clamp(&mut self, bits: u32, dx10: bool) -> u32 {
        let zero = self.cu(0);
        let one = self.cu(0x3f80_0000);
        let nan = self.is_nan(bits);
        let above = self.testk(op::U_GREATER_THAN, bits, 0x3f80_0000);
        let upper = self.sel(above, one, bits);
        let negative = self.testk(op::U_GREATER_THAN, bits, 0x7fff_ffff);
        let clamped = self.sel(negative, zero, upper);
        let on_nan = if dx10 { zero } else { bits };
        self.sel(nan, on_nan, clamped)
    }

    /// LLVM ISDOpcodes.h FMAD requires separately rounded operations;
    /// AMDGPU VOP3Instructions.td and SIInstructions.td select MAD and MAC.
    /// Mesa aco_optimizer.cpp:1117 substitutes MADMK and MADAK for MAD.
    fn mad(&mut self, a: u32, b: u32, c: u32) -> u32 {
        let [a, b, c] = [a, b, c].map(|x| self.flush_bits(x));
        let product = self.farith(op::F_MUL, a, b);
        let product = self.flush_bits(product);
        let sum = self.farith(op::F_ADD, product, c);
        self.flush_bits(sum)
    }

    /// RDNA 1 §6.2.2: scale after MAD has rounded and flushed. Preserve
    /// non-finite results, saturate exponent overflow to infinity and map −0 to +0.
    fn double_mad_result(&mut self, r: u32) -> u32 {
        let zero = self.cu(0);
        let magnitude = self.opk(op::BITWISE_AND, r, 0x7fffffff);
        let finite = self.testk(op::U_LESS_THAN, magnitude, 0x7f800000);
        let overflow = self.testk(op::U_GREATER_THAN, magnitude, 0x7effffff);
        let sign = self.opk(op::BITWISE_AND, r, 0x80000000);
        let inf = self.opk(op::BITWISE_OR, sign, 0x7f800000);
        let scaled = self.opk(op::I_ADD, r, 0x00800000);
        let scaled = self.sel(overflow, inf, scaled);
        let scaled = self.sel(finite, scaled, r);
        let nonzero = self.nz(magnitude);
        self.sel(nonzero, scaled, zero)
    }

    /// RDNA 2 §6.2.2: OMOD precedes CLAMP. Sampled gfx1036 halves map
    /// either zero to +0 but preserve the sign when a normal underflows.
    fn sampled_scale(&mut self, value: u32, mode: u32) -> u32 {
        if mode != 3 {
            let mut scaled = self.flush_bits(value);
            for _ in 0..mode {
                scaled = self.double_mad_result(scaled);
            }
            return scaled;
        }
        let exponent = self.opk(op::BITWISE_AND, value, 0x7f80_0000);
        let special = self.testk(op::I_EQUAL, exponent, 0x7f80_0000);
        let zero = self.testk(op::I_EQUAL, exponent, 0);
        let half = self.opk(op::I_SUB, value, 0x0080_0000);
        let half = self.flush_bits(half);
        let half = self.selk_keep(zero, 0, half);
        self.sel(special, value, half)
    }

    fn round_single(&mut self, kind: u32, a: u32) -> u32 {
        if !(self.combined_sampler && self.projected_masks && self.flush && !self.ieee) {
            return self.fext(kind, a);
        }
        let input = self.flush_bits(a);
        let magnitude = self.opk(op::BITWISE_AND, input, 0x7fff_ffff);
        let exact = self.testk(op::U_GREATER_THAN_EQUAL, magnitude, 0x4b00_0000);
        let zero = self.cu(0);
        let finite = self.sel(exact, zero, input);
        let rounded = self.fext(kind, finite);
        let sign = self.opk(op::BITWISE_AND, input, 0x8000_0000);
        let signed = self.op(op::BITWISE_OR, rounded, sign);
        self.sel(exact, input, signed)
    }

    fn dword_input(i: &Inst) -> bool {
        match i.encoding().name {
            "ENC_VOP1" => matches!(i.field("SRC0"), Some(256..=511)),
            "VOP1_INST_LITERAL" | "VOP1_VOP_DPP8" | "VOP1_VOP_DPP16" => true,
            "VOP1_VOP_SDWA" => i.raw[1] & 0xffffff00 == 0x00060600,
            _ => false,
        }
    }

    fn vsrc(&mut self, i: &Inst, code: u32) -> Res<Src> {
        if code >= 256 {
            return Ok(Src::Vgpr(code - 256));
        }
        Ok(Src::Uniform(self.scode32(i, code)?))
    }

    fn arg(&mut self, a: Arg, lane: u32) -> u32 {
        let mut v = match a.src {
            Src::Uniform(v) => v,
            Src::Vgpr(n) => self.vreg(n, lane),
            Src::Pair(n) => {
                let lo = self.vreg(n, lane);
                let hi = self.vreg(n + 1, lane);
                self.pair(lo, hi)
            }
        };
        v = a.select.extract(self, v, a.sext);
        if a.abs {
            v = self.opk(op::BITWISE_AND, v, 0x7fff_ffff);
        }
        if a.neg {
            v = self.opk(op::BITWISE_XOR, v, 0x8000_0000);
        }
        v
    }

    /// The page's V_MIN_F32 or V_MAX_F32 (ISA §12.7): with MODE.IEEE a
    /// signalling NaN comes back quieted, otherwise a NaN loses to the
    /// other operand; -0 is below +0.
    pub(super) fn fminmax(&mut self, max: bool, a: u32, b: u32) -> u32 {
        let [a, b] = [a, b].map(|x| if self.flush { self.flush_bits(x) } else { x });
        let r = if max {
            let o = if self.ieee {
                op::F_ORD_GREATER_THAN_EQUAL
            } else {
                op::F_ORD_GREATER_THAN
            };
            let c = self.ftest(o, a, b);
            self.sel(c, a, b)
        } else {
            let c = self.ftest(op::F_ORD_LESS_THAN, a, b);
            self.sel(c, a, b)
        };
        let or = self.op(op::BITWISE_OR, a, b);
        let and = self.op(op::BITWISE_AND, a, b);
        let one_neg = self.testk(op::I_EQUAL, or, 0x8000_0000);
        let none = self.testk(op::I_EQUAL, and, 0);
        let zeros = self.and_b(one_neg, none);
        let z = self.cu(if max { 0 } else { 0x8000_0000 });
        let r = self.sel(zeros, z, r);
        let na = self.is_nan(a);
        let nb = self.is_nan(b);
        let r = self.sel(nb, a, r);
        let r = self.sel(na, b, r);
        if !self.ieee {
            return r;
        }
        let qa = self.opk(op::BITWISE_OR, a, QUIET);
        let qb = self.opk(op::BITWISE_OR, b, QUIET);
        let ua = self.opk(op::BITWISE_AND, a, QUIET);
        let ua = self.testk(op::I_EQUAL, ua, 0);
        let sa = self.and_b(na, ua);
        let ub = self.opk(op::BITWISE_AND, b, QUIET);
        let ub = self.testk(op::I_EQUAL, ub, 0);
        let sb = self.and_b(nb, ub);
        let r = self.sel(sb, qb, r);
        self.sel(sa, qa, r)
    }

    /// V_MED3_F32 as its page writes it.
    fn fmed3(&mut self, a: u32, b: u32, c: u32) -> u32 {
        let ab = self.fminmax(false, a, b);
        let mn = self.fminmax(false, ab, c);
        let ab = self.fminmax(true, a, b);
        let mx = self.fminmax(true, ab, c);
        let bc = self.fminmax(true, b, c);
        let ac = self.fminmax(true, a, c);
        let [ea, eb] = [a, b].map(|x| {
            if self.flush && self.half_mode == 0xc0 && !self.ieee {
                let x = self.flush_bits(x);
                self.test(op::I_EQUAL, mx, x)
            } else {
                self.ftest(op::F_ORD_EQUAL, mx, x)
            }
        });
        let r = self.sel(eb, ac, ab);
        let r = self.sel(ea, bc, r);
        let na = self.is_nan(a);
        let nb = self.is_nan(b);
        let nc = self.is_nan(c);
        let n = self.or_b(na, nb);
        let n = self.or_b(n, nc);
        self.sel(n, mn, r)
    }

    /// Truncation to a 32-bit integer with NaN giving 0 and values out of
    /// range saturating (V_CVT_I32_F32, V_CVT_U32_F32).
    fn f2i(&mut self, a: u32, signed: bool) -> u32 {
        let a = if self.flush { self.flush_bits(a) } else { a };
        self.m.f32_to_int_sat(self.glsl, a, signed)
    }

    fn selk_keep(&mut self, c: u32, k: u32, x: u32) -> u32 {
        let k = self.cu(k);
        self.sel(c, k, x)
    }

    fn i2f(&mut self, a: u32, signed: bool) -> u32 {
        let o = if signed {
            op::CONVERT_S_TO_F
        } else {
            op::CONVERT_U_TO_F
        };
        let f32t = self.m.t_f32();
        let r = self.m.emit(o, f32t, &[a]);
        self.u(r)
    }

    /// V_MUL_LEGACY_F32's zero rule: a zero factor gives +0.
    fn legacy_zero(&mut self, a: u32, b: u32) -> u32 {
        let z = self.m.c_f32(0);
        let fa = self.f(a);
        let fb = self.f(b);
        let za = self.test(op::F_ORD_EQUAL, fa, z);
        let zb = self.test(op::F_ORD_EQUAL, fb, z);
        self.or_b(za, zb)
    }

    /// V_CMP_CLASS_F32: whether the class of `a` is one of those `mask`
    /// selects (ISA §12.9).
    fn class(&mut self, a: u32, mask: u32) -> u32 {
        let mag = self.opk(op::BITWISE_AND, a, 0x7fff_ffff);
        let neg = self.testk(op::U_GREATER_THAN, a, 0x7fff_ffff);
        let pick = |t: &mut Tx, n: u32, p: u32| t.selk(neg, n, p);
        let normal = pick(self, 3, 8);
        let denorm = pick(self, 4, 7);
        let zero = pick(self, 5, 6);
        let inf = pick(self, 2, 9);
        let q = self.opk(op::BITWISE_AND, a, QUIET);
        let quiet = self.nz(q);
        let nan = self.selk(quiet, 1, 0);
        let is_den = self.testk(op::U_LESS_THAN, mag, 0x80_0000);
        let r = self.sel(is_den, denorm, normal);
        let is_zero = self.testk(op::I_EQUAL, mag, 0);
        let r = self.sel(is_zero, zero, r);
        let is_inf = self.testk(op::I_EQUAL, mag, 0x7f80_0000);
        let r = self.sel(is_inf, inf, r);
        let is_nan = self.testk(op::U_GREATER_THAN, mag, 0x7f80_0000);
        let idx = self.sel(is_nan, nan, r);
        let s = self.op(op::SHIFT_RIGHT_LOGICAL, mask, idx);
        let s = self.opk(op::BITWISE_AND, s, 1);
        self.nz(s)
    }

    fn vcmp(&mut self, i: &Inst, cmp: &str, ty: &str, x: &[u32]) -> Res<u32> {
        let (a, b) = (x[0], x[1]);
        if ty == "F32" {
            let ord = |t: &mut Tx, o: u16| t.ftest(o, a, b);
            return Ok(match cmp {
                "F" => self.m.c_bool(false),
                "TRU" => self.m.c_bool(true),
                "LT" => ord(self, op::F_ORD_LESS_THAN),
                "EQ" => ord(self, op::F_ORD_EQUAL),
                "LE" => ord(self, op::F_ORD_LESS_THAN_EQUAL),
                "GT" => ord(self, op::F_ORD_GREATER_THAN),
                "LG" => ord(self, op::F_ORD_NOT_EQUAL),
                "GE" => ord(self, op::F_ORD_GREATER_THAN_EQUAL),
                "NGE" => ord(self, op::F_UNORD_LESS_THAN),
                "NLG" => ord(self, op::F_UNORD_EQUAL),
                "NGT" => ord(self, op::F_UNORD_LESS_THAN_EQUAL),
                "NLE" => ord(self, op::F_UNORD_GREATER_THAN),
                "NEQ" => ord(self, op::F_UNORD_NOT_EQUAL),
                "NLT" => ord(self, op::F_UNORD_GREATER_THAN_EQUAL),
                "O" | "U" => {
                    let na = self.is_nan(a);
                    let nb = self.is_nan(b);
                    let u = self.or_b(na, nb);
                    if cmp == "U" { u } else { self.not_b(u) }
                }
                "CLASS" => self.class(a, b),
                _ => return unsupported(i, "compare"),
            });
        }
        Ok(match cmp {
            "F" => self.m.c_bool(false),
            "T" => self.m.c_bool(true),
            _ => {
                let Some(o) = cmp_op(cmp, matches!(ty, "I32" | "I64")) else {
                    return unsupported(i, "compare");
                };
                self.test(o, a, b)
            }
        })
    }

    /// The 24-bit operand of the I24 and U24 multiplies.
    fn int24(&mut self, a: u32, signed: bool) -> u32 {
        if signed {
            let l = self.opk(op::SHIFT_LEFT_LOGICAL, a, 8);
            self.opk(op::SHIFT_RIGHT_ARITHMETIC, l, 8)
        } else {
            self.opk(op::BITWISE_AND, a, 0xff_ffff)
        }
    }

    /// V_PERM_B32's byte `sel` of `{a, b}` (`ab` as a `u64`).
    fn perm_byte(&mut self, ab: u32, sel: u32) -> u32 {
        let k = self.opk(op::BITWISE_AND, sel, 7);
        let sh = self.opk(op::SHIFT_LEFT_LOGICAL, k, 3);
        let sh = self.zext(sh);
        let v = self.op64(op::SHIFT_RIGHT_LOGICAL, ab, sh);
        let v = self.lo(v);
        let byte = self.opk(op::BITWISE_AND, v, 0xff);
        let s = self.opk(op::I_SUB, sel, 8);
        let s = self.opk(op::SHIFT_LEFT_LOGICAL, s, 4);
        let s = self.opk(op::I_ADD, s, 15);
        let s = self.zext(s);
        let sign = self.op64(op::SHIFT_RIGHT_LOGICAL, ab, s);
        let sign = self.lo(sign);
        let sign = self.opk(op::BITWISE_AND, sign, 1);
        let sign = self.opk(op::I_MUL, sign, 0xff);
        let r = self.selk_keep_lt(sel, 8, byte, sign);
        let twelve = self.testk(op::I_EQUAL, sel, 12);
        let r = self.selk_keep(twelve, 0, r);
        let big = self.testk(op::U_GREATER_THAN_EQUAL, sel, 13);
        self.selk_keep(big, 0xff, r)
    }

    fn selk_keep_lt(&mut self, x: u32, k: u32, a: u32, b: u32) -> u32 {
        let c = self.testk(op::U_LESS_THAN, x, k);
        self.sel(c, a, b)
    }

    /// RDNA VOP2 47. The FP16 subnormal step is 2^-24. For biased
    /// exponents 103..112 shift the full significand by 126 - exponent.
    /// Finite overflow rounds toward zero; retain the high NaN payload.
    pub(super) fn half_rtz(&mut self, bits: u32) -> u32 {
        let top = self.opk(op::SHIFT_RIGHT_LOGICAL, bits, 16);
        let sign = self.opk(op::BITWISE_AND, top, 0x8000);
        let mag = self.opk(op::BITWISE_AND, bits, 0x7fff_ffff);
        let exponent = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let norm = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 13);
        let norm = self.opk(op::I_SUB, norm, 112 << 10);
        let frac = self.opk(op::BITWISE_AND, mag, 0x7f_ffff);
        let full = self.opk(op::BITWISE_OR, frac, 1 << 23);
        let bias = self.cu(126);
        let shift = self.op(op::I_SUB, bias, exponent);
        let shift = self.opk(op::BITWISE_AND, shift, 31);
        let sub = self.op(op::SHIFT_RIGHT_LOGICAL, full, shift);
        let zero = self.cu(0);
        let tiny = self.testk(op::U_LESS_THAN, exponent, 103);
        let sub = self.sel(tiny, zero, sub);
        let small = self.testk(op::U_LESS_THAN, exponent, 113);
        let finite = self.sel(small, sub, norm);
        let overflow = self.testk(op::U_GREATER_THAN_EQUAL, exponent, 143);
        let max = self.cu(0x7bff);
        let finite = self.sel(overflow, max, finite);
        let payload = self.opk(op::SHIFT_RIGHT_LOGICAL, frac, 13);
        let nan = self.opk(op::BITWISE_OR, payload, 0x7e00);
        let nz = self.nz(frac);
        let inf = self.cu(0x7c00);
        let special = self.sel(nz, nan, inf);
        let nonfinite = self.testk(op::I_EQUAL, exponent, 255);
        let result = self.sel(nonfinite, special, finite);
        self.op(op::BITWISE_OR, sign, result)
    }

    /// RDNA 2 section 12.12, opcodes 872-875. Native wave64 sweeps on
    /// gfx1036 and gfx1150 (not PS5 gfx1013), MODE c0, IEEE off, agreed
    /// for every binary32 input in either half: NaNs map to zero, clamp
    /// before scaling, then round the exact product once to nearest even.
    /// An f32 multiply would round 0x38400180 * 32767 to a false tie.
    fn norm16(&mut self, a: u32, signed: bool) -> u32 {
        let mag = if signed {
            self.opk(op::BITWISE_AND, a, 0x7fff_ffff)
        } else {
            a
        };
        let invalid = self.testk(op::U_GREATER_THAN, mag, 0x7f80_0000);
        let mag = self.selk_keep(invalid, 0, mag);
        let one = self.cu(1f32.to_bits());
        let mag = self.ext(self.u32t, glsl::U_MIN, &[mag, one]);
        let frac = self.opk(op::BITWISE_AND, mag, 0x7f_ffff);
        let mant = self.opk(op::BITWISE_OR, frac, 0x80_0000);
        let mant = self.zext(mant);
        let product = self.opk64(op::I_MUL, mant, if signed { 32767 } else { 65535 });
        let exp = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 23);
        let bias = self.cu(150);
        let shift = self.op(op::I_SUB, bias, exp);
        let limit = self.cu(41);
        let shift = self.ext(self.u32t, glsl::U_MIN, &[shift, limit]);
        let shift = self.zext(shift);
        let truncated = self.op64(op::SHIFT_RIGHT_LOGICAL, product, shift);
        let odd = self.opk64(op::BITWISE_AND, truncated, 1);
        let half_bit = self.opk64(op::I_SUB, shift, 1);
        let one = self.cu64(1);
        let half = self.op64(op::SHIFT_LEFT_LOGICAL, one, half_bit);
        let below = self.opk64(op::I_SUB, half, 1);
        let bias = self.op64(op::I_ADD, below, odd);
        let biased = self.op64(op::I_ADD, product, bias);
        let rounded = self.op64(op::SHIFT_RIGHT_LOGICAL, biased, shift);
        let value = self.lo(rounded);
        if !signed {
            return value;
        }
        let zero = self.cu(0);
        let neg = self.op(op::I_SUB, zero, value);
        let negative = self.testk(op::U_GREATER_THAN, a, 0x7fff_ffff);
        let result = self.sel(negative, neg, value);
        self.opk(op::BITWISE_AND, result, 65535)
    }

    fn packed_channel(&mut self, name: &str, a: u32) -> u32 {
        match name {
            "V_CVT_PK_U16_U32" => {
                let hi = self.cu(65535);
                self.ext(self.u32t, glsl::U_MIN, &[a, hi])
            }
            "V_CVT_PK_I16_I32" => {
                let x = self.m.emit(op::BITCAST, self.i32t, &[a]);
                let lo = self.m.c_i32(-32768);
                let hi = self.m.c_i32(32767);
                let x = self.ext(self.i32t, glsl::S_CLAMP, &[x, lo, hi]);
                let bits = self.m.bitcast(self.u32t, x);
                self.opk(op::BITWISE_AND, bits, 65535)
            }
            _ => self.norm16(a, name == "V_CVT_PKNORM_I16_F32"),
        }
    }

    /// RDNA 2 VOP3 333, 346–349 and 369. Only the round bit of each
    /// component participates in LERP. SAD carries across components.
    fn pixel_integer(&mut self, name: &str, a: u32, b: u32, c: u32) -> u32 {
        let width = match name {
            "V_SAD_U32" => 32,
            "V_SAD_U16" => 16,
            _ => 8,
        };
        let zero = self.cu(0);
        let mut result = zero;
        for index in 0..32 / width {
            let shift = index * width;
            let part = Subword { shift, width };
            let x = part.extract(self, a, false);
            let y = part.extract(self, b, false);
            let value = if name == "V_LERP_U8" {
                let bit = Subword { shift, width: 1 }.extract(self, c, false);
                let sum = self.op(op::I_ADD, x, y);
                let rounded = self.op(op::I_ADD, sum, bit);
                let avg = self.opk(op::SHIFT_RIGHT_LOGICAL, rounded, 1);
                self.opk(op::SHIFT_LEFT_LOGICAL, avg, shift)
            } else {
                let hi = self.ext(self.u32t, glsl::U_MAX, &[x, y]);
                let lo = self.ext(self.u32t, glsl::U_MIN, &[x, y]);
                let diff = self.op(op::I_SUB, hi, lo);
                if name == "V_MSAD_U8" {
                    let include = self.nz(y);
                    self.sel(include, diff, zero)
                } else {
                    diff
                }
            };
            result = self.op(op::I_ADD, result, value);
        }
        if name == "V_LERP_U8" {
            return result;
        }
        if name == "V_SAD_HI_U8" {
            result = self.opk(op::SHIFT_LEFT_LOGICAL, result, 16);
        }
        self.op(op::I_ADD, result, c)
    }

    /// The value one lane of a value-producing instruction computes.
    fn vvalue(&mut self, i: &Inst, x: &[u32], lane: u32, d: u32, mask: u32) -> Res<u32> {
        let name = i.name();
        let need = |n: usize| -> Res<()> {
            if x.len() < n {
                unsupported(i, "operands")
            } else {
                Ok(())
            }
        };
        need(1)?;
        let a = x[0];
        let b = x.get(1).copied().unwrap_or(a);
        let c = x.get(2).copied().unwrap_or(a);
        if self.wave_result_mode(i) {
            if let Some(cube) = Cube::decode(i) {
                need(3)?;
                return Ok(cube.emit(self, [a, b, c]));
            }
            if let Some(result) = self.wave_decompose(i, a) {
                return Ok(result);
            }
        }
        if self.combined_sampler
            && self.projected_masks
            && self.flush
            && !self.ieee
            && let Some(cube) = Cube::decode(i)
        {
            need(3)?;
            return Ok(cube.emit(self, [a, b, c]));
        }
        Ok(match name {
            "V_LERP_U8" | "V_SAD_U8" | "V_SAD_HI_U8" | "V_SAD_U16" | "V_SAD_U32" | "V_MSAD_U8" => {
                need(3)?;
                self.pixel_integer(name, a, b, c)
            }
            "V_MOV_B32" => a,
            "V_NOT_B32" => self.not(a),
            "V_BFREV_B32" => self.un(op::BIT_REVERSE, a),
            "V_FFBH_U32" => self.clz(a),
            "V_FFBL_B32" => self.lsb(a),
            "V_FFBH_I32" => self.cls(a),
            "V_CVT_PK_U16_U32"
            | "V_CVT_PK_I16_I32"
            | "V_CVT_PKNORM_I16_F32"
            | "V_CVT_PKNORM_U16_F32" => {
                let integer = i.isa == crate::Isa::Ps5
                    && matches!(name, "V_CVT_PK_U16_U32" | "V_CVT_PK_I16_I32");
                let wave_pack = self.wave_result_mode(i)
                    && matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
                    && matches!(i.field("SRC2"), Some(0 | 128));
                if !integer
                    && !wave_pack
                    && (self.stage != super::Stage::Pixel
                        || self.kat
                        || i.words() != 2
                        || i.raw[0] & 0xff00 != 0
                        || !matches!(i.raw[1] >> 18, 0 | 128))
                {
                    return unsupported(i, "packed pixel conversion modifiers or stage");
                }
                let lo = self.packed_channel(name, a);
                let hi = self.packed_channel(name, b);
                let hi = self.opk(op::SHIFT_LEFT_LOGICAL, hi, 16);
                self.op(op::BITWISE_OR, lo, hi)
            }
            "V_CVT_PKRTZ_F16_F32" => {
                let lo = self.half_rtz(a);
                let hi = self.half_rtz(b);
                let hi = self.opk(op::SHIFT_LEFT_LOGICAL, hi, 16);
                self.op(op::BITWISE_OR, lo, hi)
            }
            "V_CVT_F32_I32" => self.i2f(a, true),
            "V_CVT_F32_U32" => self.i2f(a, false),
            "V_CVT_I32_F32" => self.f2i(a, true),
            "V_CVT_U32_F32" => self.f2i(a, false),
            "V_CVT_RPI_I32_F32" | "V_CVT_FLR_I32_F32" => {
                let v = if name == "V_CVT_RPI_I32_F32" {
                    let h = self.cu(0x3f00_0000);
                    self.farith(op::F_ADD, a, h)
                } else {
                    a
                };
                let fl = self.fext(glsl::FLOOR, v);
                self.f2i(fl, true)
            }
            "V_CVT_F32_UBYTE0" | "V_CVT_F32_UBYTE1" | "V_CVT_F32_UBYTE2" | "V_CVT_F32_UBYTE3" => {
                let k = u32::from(name.as_bytes()[name.len() - 1] - b'0');
                let s = self.opk(op::SHIFT_RIGHT_LOGICAL, a, 8 * k);
                let s = self.opk(op::BITWISE_AND, s, 0xff);
                self.i2f(s, false)
            }
            "V_LOG_F32"
                if i.isa == crate::Isa::Ps5
                    && (self.kat
                        || self.snapshot_rcp
                        || self.waves.is_some()
                        || self.quad
                        || self.discard
                        || (self.implicit_sampler && self.projected_masks))
                    && self.flush
                    && !self.ieee
                    && (Self::dword_input(i)
                        || ((self.wave64 || self.snapshot_rcp)
                            && i.encoding().name == "VOP1_VOP_SDWA"
                            && matches!(i.raw[1] & 0xffffff00, 0x00260600 | 0x00160600))) =>
            {
                self.ps5_log(a)
            }
            "V_EXP_F32"
                if i.isa == crate::Isa::Ps5
                    && (self.kat
                        || self.snapshot_rcp
                        || self.waves.is_some()
                        || self.quad
                        || self.discard
                        || (self.implicit_sampler && self.projected_masks))
                    && self.flush
                    && !self.ieee
                    && Self::dword_input(i) =>
            {
                self.ps5_exp(a)
            }
            "V_RCP_IFLAG_F32"
                if i.isa == crate::Isa::Ps5
                    && (self.kat || self.waves.is_some() || self.wide_snapshot.is_some())
                    && self.flush
                    && !self.ieee
                    && Self::dword_input(i) =>
            {
                self.ps5_rcp(a)
            }
            "V_RCP_F32"
                if i.isa == crate::Isa::Ps5
                    && (self.kat
                        || self.waves.is_some()
                        || self.quad
                        || self.snapshot_rcp
                        || self.mixed_rcp
                        || self.wide_snapshot.is_some()) =>
            {
                self.ps5_rcp(a)
            }
            "V_TRUNC_F32" => self.round_single(glsl::TRUNC, a),
            "V_CEIL_F32" => self.round_single(glsl::CEIL, a),
            "V_RNDNE_F32" => self.round_single(glsl::ROUND_EVEN, a),
            "V_FRACT_F32" => self.fract_f32(a),
            "V_FLOOR_F32" => self.round_single(glsl::FLOOR, a),
            "V_CNDMASK_B32" => {
                need(2)?;
                let index = self.bit_index(lane);
                let s = self.op(op::SHIFT_RIGHT_LOGICAL, mask, index);
                let s = self.opk(op::BITWISE_AND, s, 1);
                let on = self.nz(s);
                self.sel(on, b, a)
            }
            "V_ADD_F32" => self.farith(op::F_ADD, a, b),
            "V_SUB_F32" => self.farith(op::F_SUB, a, b),
            "V_SUBREV_F32" => self.farith(op::F_SUB, b, a),
            "V_MUL_F32" if self.point => {
                let a = self.flush_bits(a);
                let b = self.flush_bits(b);
                let product = self.farith(op::F_MUL, a, b);
                self.flush_bits(product)
            }
            "V_MUL_F32" => self.farith(op::F_MUL, a, b),
            "V_MUL_LEGACY_F32" => {
                let p = self.farith(op::F_MUL, a, b);
                let z = self.legacy_zero(a, b);
                self.selk_keep(z, 0, p)
            }
            "V_MAC_F32" => self.mad(a, b, d),
            "V_MAD_F32" | "V_MADMK_F32" | "V_MADAK_F32" => {
                need(3)?;
                self.mad(a, b, c)
            }
            "V_FMA_F32" | "V_FMAMK_F32" | "V_FMAAK_F32" => {
                need(3)?;
                self.fma(a, b, c)
            }
            "V_FMAC_F32" => self.fma(a, b, d),
            "V_FMA_LEGACY_F32" | "V_FMAC_LEGACY_F32" => {
                let acc = if name == "V_FMA_LEGACY_F32" {
                    need(3)?;
                    c
                } else {
                    d
                };
                let f = self.fma(a, b, acc);
                let zero = self.cu(0);
                let s = self.farith(op::F_ADD, zero, acc);
                let z = self.legacy_zero(a, b);
                self.sel(z, s, f)
            }
            "V_MIN_F32" => self.fminmax(false, a, b),
            "V_MAX_F32" => self.fminmax(true, a, b),
            "V_MIN3_F32" | "V_MAX3_F32" => {
                need(3)?;
                let max = name == "V_MAX3_F32";
                let r = self.fminmax(max, a, b);
                self.fminmax(max, r, c)
            }
            "V_MED3_F32" => {
                need(3)?;
                self.fmed3(a, b, c)
            }
            "V_LDEXP_F32" => {
                let n = self.m.emit(op::BITCAST, self.i32t, &[b]);
                let lo = self.m.c_i32(-320);
                let hi = self.m.c_i32(320);
                let n = self.ext(self.i32t, glsl::S_CLAMP, &[n, lo, hi]);
                let fa = self.f(a);
                let f32t = self.m.t_f32();
                let r = self.ext(f32t, glsl::LDEXP, &[fa, n]);
                self.u(r)
            }
            "V_MUL_I32_I24" | "V_MUL_U32_U24" => {
                let s = name == "V_MUL_I32_I24";
                let p = self.int24(a, s);
                let q = self.int24(b, s);
                self.op(op::I_MUL, p, q)
            }
            "V_MUL_HI_I32_I24" | "V_MUL_HI_U32_U24" => {
                let s = name == "V_MUL_HI_I32_I24";
                let p = self.int24(a, s);
                let q = self.int24(b, s);
                self.mul_hi(p, q, s)
            }
            "V_MAD_I32_I24" | "V_MAD_U32_U24" => {
                need(3)?;
                let s = name == "V_MAD_I32_I24";
                let p = self.int24(a, s);
                let q = self.int24(b, s);
                let m = self.op(op::I_MUL, p, q);
                self.op(op::I_ADD, m, c)
            }
            "V_MIN_I32" | "V_MAX_I32" | "V_MIN_U32" | "V_MAX_U32" => {
                let e = match name {
                    "V_MIN_I32" => glsl::S_MIN,
                    "V_MAX_I32" => glsl::S_MAX,
                    "V_MIN_U32" => glsl::U_MIN,
                    _ => glsl::U_MAX,
                };
                self.ext(self.u32t, e, &[a, b])
            }
            "V_MIN3_I32" | "V_MAX3_I32" | "V_MIN3_U32" | "V_MAX3_U32" => {
                need(3)?;
                let e = match name {
                    "V_MIN3_I32" => glsl::S_MIN,
                    "V_MAX3_I32" => glsl::S_MAX,
                    "V_MIN3_U32" => glsl::U_MIN,
                    _ => glsl::U_MAX,
                };
                let r = self.ext(self.u32t, e, &[a, b]);
                self.ext(self.u32t, e, &[r, c])
            }
            "V_MED3_I32" | "V_MED3_U32" => {
                need(3)?;
                let e = if name == "V_MED3_I32" {
                    glsl::S_MAX
                } else {
                    glsl::U_MAX
                };
                let ab = self.ext(self.u32t, e, &[a, b]);
                let m = self.ext(self.u32t, e, &[ab, c]);
                let bc = self.ext(self.u32t, e, &[b, c]);
                let ac = self.ext(self.u32t, e, &[a, c]);
                let ea = self.test(op::I_EQUAL, m, a);
                let eb = self.test(op::I_EQUAL, m, b);
                let r = self.sel(eb, ac, ab);
                self.sel(ea, bc, r)
            }
            "V_LSHRREV_B32" | "V_ASHRREV_I32" | "V_LSHLREV_B32" => {
                let o = match name {
                    "V_LSHRREV_B32" => op::SHIFT_RIGHT_LOGICAL,
                    "V_ASHRREV_I32" => op::SHIFT_RIGHT_ARITHMETIC,
                    _ => op::SHIFT_LEFT_LOGICAL,
                };
                let n = self.opk(op::BITWISE_AND, a, 31);
                self.op(o, b, n)
            }
            "V_AND_B32" => self.op(op::BITWISE_AND, a, b),
            "V_OR_B32" => self.op(op::BITWISE_OR, a, b),
            "V_XOR_B32" => self.op(op::BITWISE_XOR, a, b),
            "V_XNOR_B32" => {
                let r = self.op(op::BITWISE_XOR, a, b);
                self.not(r)
            }
            "V_ADD_NC_U32" | "V_ADD_NC_I32" => self.op(op::I_ADD, a, b),
            "V_SUB_NC_U32" | "V_SUB_NC_I32" => self.op(op::I_SUB, a, b),
            "V_SUBREV_NC_U32" => self.op(op::I_SUB, b, a),
            "V_BFE_U32" | "V_BFE_I32" => {
                need(3)?;
                let off = self.opk(op::BITWISE_AND, b, 31);
                let w = self.opk(op::BITWISE_AND, c, 31);
                self.bfe(a, off, w, name == "V_BFE_I32", 32)
            }
            "V_BFI_B32" => {
                need(3)?;
                let x = self.op(op::BITWISE_AND, a, b);
                let na = self.not(a);
                let y = self.op(op::BITWISE_AND, na, c);
                self.op(op::BITWISE_OR, x, y)
            }
            "V_ALIGNBIT_B32" | "V_ALIGNBYTE_B32" => {
                need(3)?;
                let ab = self.pair(b, a);
                let n = if name == "V_ALIGNBIT_B32" {
                    self.opk(op::BITWISE_AND, c, 31)
                } else {
                    let n = self.opk(op::BITWISE_AND, c, 3);
                    self.opk(op::SHIFT_LEFT_LOGICAL, n, 3)
                };
                let n = self.zext(n);
                let r = self.op64(op::SHIFT_RIGHT_LOGICAL, ab, n);
                self.lo(r)
            }
            "V_MUL_LO_U32" => self.op(op::I_MUL, a, b),
            "V_MUL_HI_U32" => self.mul_hi(a, b, false),
            "V_MUL_HI_I32" => self.mul_hi(a, b, true),
            "V_XOR3_B32" | "V_OR3_B32" | "V_ADD3_U32" => {
                need(3)?;
                let o = match name {
                    "V_XOR3_B32" => op::BITWISE_XOR,
                    "V_OR3_B32" => op::BITWISE_OR,
                    _ => op::I_ADD,
                };
                let r = self.op(o, a, b);
                self.op(o, r, c)
            }
            "V_PERM_B32" => {
                need(3)?;
                let ab = self.pair(b, a);
                let mut r = self.cu(0);
                for k in 0..4 {
                    let s = self.opk(op::SHIFT_RIGHT_LOGICAL, c, 8 * k);
                    let s = self.opk(op::BITWISE_AND, s, 0xff);
                    let v = self.perm_byte(ab, s);
                    let v = self.opk(op::SHIFT_LEFT_LOGICAL, v, 8 * k);
                    r = self.op(op::BITWISE_OR, r, v);
                }
                r
            }
            "V_XAD_U32" => {
                need(3)?;
                let r = self.op(op::BITWISE_XOR, a, b);
                self.op(op::I_ADD, r, c)
            }
            "V_LSHL_ADD_U32" | "V_LSHL_OR_B32" => {
                need(3)?;
                let n = self.opk(op::BITWISE_AND, b, 31);
                let s = self.op(op::SHIFT_LEFT_LOGICAL, a, n);
                let o = if name == "V_LSHL_ADD_U32" {
                    op::I_ADD
                } else {
                    op::BITWISE_OR
                };
                self.op(o, s, c)
            }
            "V_ADD_LSHL_U32" => {
                need(3)?;
                let s = self.op(op::I_ADD, a, b);
                let n = self.opk(op::BITWISE_AND, c, 31);
                self.op(op::SHIFT_LEFT_LOGICAL, s, n)
            }
            "V_AND_OR_B32" => {
                need(3)?;
                let s = self.op(op::BITWISE_AND, a, b);
                self.op(op::BITWISE_OR, s, c)
            }
            "V_BFM_B32" => self.bfm(a, b),
            "V_BCNT_U32_B32" => {
                let n = self.un(op::BIT_COUNT, a);
                self.op(op::I_ADD, n, b)
            }
            "V_MBCNT_LO_U32_B32" | "V_MBCNT_HI_U32_B32"
                if self.wave64 || name == "V_MBCNT_LO_U32_B32" =>
            {
                let index = self.bit_index(lane);
                let one = self.cu(1);
                let m = self.op(op::SHIFT_LEFT_LOGICAL, one, index);
                let m = self.op(op::I_SUB, m, one);
                let m = if self.wave64 {
                    let all = self.cu(u32::MAX);
                    let zero = self.cu(0);
                    if name == "V_MBCNT_LO_U32_B32" {
                        self.lane_word(m, all, lane)
                    } else {
                        self.lane_word(zero, m, lane)
                    }
                } else {
                    m
                };
                let v = self.op(op::BITWISE_AND, a, m);
                let n = self.un(op::BIT_COUNT, v);
                self.op(op::I_ADD, n, b)
            }
            "V_MBCNT_HI_U32_B32" => b,
            _ => return unsupported(i, "vector ALU"),
        })
    }

    /// One lane of a carry instruction: the value and the carry-out.
    fn vcarry(&mut self, i: &Inst, x: &[u32], cin: u32) -> Res<(u32, u32)> {
        let name = i.name();
        if x.len() < 2 {
            return unsupported(i, "operands");
        }
        let (a, b) = (x[0], x[1]);
        let rev = name.starts_with("V_SUBREV");
        let (p, q) = if rev { (b, a) } else { (a, b) };
        let with_cin = name.contains("_CI_");
        let c = if with_cin { cin } else { self.cu(0) };
        let x64 = self.zext(p);
        let y64 = self.zext(q);
        let c64 = self.zext(c);
        if name.starts_with("V_ADD") {
            let s = self.op64(op::I_ADD, x64, y64);
            let s = self.op64(op::I_ADD, s, c64);
            let h = self.hi(s);
            let carry = self.nz(h);
            Ok((self.lo(s), carry))
        } else {
            let r = self.op(op::I_SUB, p, q);
            let r = self.op(op::I_SUB, r, c);
            let yc = self.op64(op::I_ADD, y64, c64);
            let borrow = self.test(op::U_GREATER_THAN, yc, x64);
            Ok((r, borrow))
        }
    }

    fn vfield(&self, i: &Inst, name: &str) -> Res<u32> {
        match i.field(name) {
            Some(v) => Ok(v),
            None => unsupported(i, &format!("no {name} field")),
        }
    }

    /// V_READFIRSTLANE_B32, V_READLANE_B32 and V_WRITELANE_B32, which run
    /// once for the wave.
    fn lane_access(&mut self, i: &Inst) -> Res<()> {
        if !self.kat
            && self.waves.is_none()
            && !(self.wide_snapshot.is_some() && i.name() == "V_READFIRSTLANE_B32")
        {
            return unsupported(i, "another lane's register in the graphics form");
        }
        let name = i.name();
        let d = self.vfield(i, "VDST")?;
        let mask = if self.wave64 { 63 } else { 31 };
        if self.wave64
            && ["ABS", "NEG", "OMOD", "CLAMP", "OP_SEL"]
                .iter()
                .any(|key| i.field(key).unwrap_or(0) != 0)
        {
            return unsupported(i, "wave64 lane access modifiers");
        }
        if name == "V_WRITELANE_B32" {
            let s = self.vfield(i, "SRC0")?;
            let v = self.scode32(i, s)?;
            let l = self.vfield(i, "SRC1")?;
            let l = self.scode32(i, l)?;
            let l = self.opk(op::BITWISE_AND, l, mask);
            if d > 255 {
                return unsupported(i, "VGPR");
            }
            self.set_vreg(d, l, v);
            return Ok(());
        }
        let s = self.vfield(i, "SRC0")?;
        if s < 256 {
            return unsupported(i, "a source that is not a VGPR");
        }
        let lane = if name == "V_READLANE_B32" {
            let l = self.vfield(i, "SRC1")?;
            if self.wave64 && l == d {
                return unsupported(i, "wave64 overlap between lane index and destination");
            }
            let l = self.scode32(i, l)?;
            self.opk(op::BITWISE_AND, l, mask)
        } else {
            let e = self.sreg(EXEC_LO);
            let first = self.lsb(e);
            let z = self.testk(op::I_EQUAL, e, 0);
            if self.wave64 {
                let upper = self.sreg(EXEC_LO + 1);
                let bit = self.lsb(upper);
                let index = self.opk(op::I_ADD, bit, 32);
                let empty = self.testk(op::I_EQUAL, upper, 0);
                let other = self.selk_keep(empty, 0, index);
                self.sel(z, other, first)
            } else {
                self.selk_keep(z, 0, first)
            }
        };
        let v = self.vreg(s - 256, lane);
        if d > 127 {
            return unsupported(i, "scalar destination");
        }
        self.set_sreg(d, v);
        Ok(())
    }

    /// RDNA 1 §§13.3.9–10, tables 87–89. Pack one row of source
    /// columns at lift time. Masked destinations still supply reads.
    /// On gfx1036 FI=0 and BC=0 also preserves the old destination for
    /// an inactive source. DPP8 has implicit zero fill instead.
    pub(super) fn dpp(&mut self, i: &Inst) -> Res<()> {
        let enc = i.encoding().name;
        let eight = enc.ends_with("DPP8");
        let unary = enc.starts_with("VOP1");
        let ps5 = i.isa == crate::Isa::Ps5;
        let supported = if !ps5 {
            !eight
                && !unary
                && matches!(
                    i.name(),
                    "V_ADD_NC_U32" | "V_ADD_F32" | "V_MIN_U32" | "V_MIN_F32" | "V_MAX_F32"
                )
        } else if unary {
            matches!(
                i.op().opcode, 1 | 5..=8 | 12..=13 | 17..=20 | 33..=37 | 39 | 42..=43 | 55..=59 | 66..=68
            )
        } else {
            matches!(
                i.op().opcode, 1 | 3..=5 | 7..=12 | 15..=20 | 22 | 24 | 26..=31 | 37..=39 | 43 | 47
            )
        };
        if !supported
            || (!self.kat && (self.stage != super::Stage::Compute || self.waves.is_none()))
        {
            return unsupported(i, "DPP wave operation");
        }
        let bits = i.raw[1];
        let ctrl = bits >> 8 & 511;
        if !eight && bits & 0xf20000 != 0 {
            return unsupported(i, "DPP16 modifiers or reserved bit");
        }
        let fi = if eight {
            i.raw[0] & 511 == 234
        } else {
            bits & 0x40000 != 0
        };
        let bound = eight || bits & 0x80000 != 0;
        let masks = if eight { 255 } else { bits >> 24 };
        let mut cols = [0u32; 2];
        let mut valid = 0u32;
        for l in 0..16u32 {
            let src = match ctrl {
                _ if eight => (l & 8) | (bits >> (8 + 3 * (l & 7)) & 7),
                0..=255 => (l & 12) | (ctrl >> (2 * (l & 3)) & 3),
                0x101..=0x10f => l + (ctrl & 15),
                0x111..=0x11f => l.wrapping_sub(ctrl & 15),
                0x121..=0x12f => l.wrapping_sub(ctrl & 15) & 15,
                0x140 => l ^ 15,
                0x141 => l ^ 7,
                _ => return unsupported(i, "DPP16 control"),
            };
            if src < 16 {
                cols[l as usize / 8] |= src << (4 * (l & 7));
                valid |= 1 << l;
            }
        }
        let writes = |base: u32| {
            let mut mask = 0;
            for l in 0..32 {
                if masks >> (4 + (l + base) / 16) & 1 != 0 && masks >> (l / 4 % 4) & 1 != 0 {
                    mask |= 1 << l;
                }
            }
            mask
        };
        let exec = self.sreg(EXEC_LO);
        let enabled = self.opk(op::BITWISE_AND, exec, writes(0));
        let upper = self.wave64.then(|| {
            let hi = self.sreg(EXEC_LO + 1);
            self.opk(op::BITWISE_AND, hi, writes(32))
        });
        let a = bits & 255;
        let b = i.raw[0] >> 9 & 255;
        let d = self.vfield(i, "VDST")?;
        let zero = self.cu(0);
        let relative = match i.name() {
            "V_MOVRELD_B32" | "V_MOVRELS_B32" | "V_MOVRELSD_B32" => {
                let m = self.sreg(124);
                let read = i.name() != "V_MOVRELD_B32";
                let write = i.name() != "V_MOVRELS_B32";
                let last = (if read { a } else { 0 }).max(if write { d } else { 0 });
                let ok = self.testk(op::U_LESS_THAN, m, 256 - last);
                let from = if read {
                    self.opk(op::I_ADD, m, a)
                } else {
                    self.cu(a)
                };
                let to = if write {
                    self.opk(op::I_ADD, m, d)
                } else {
                    self.cu(d)
                };
                Some((from, to, ok))
            }
            _ => None,
        };
        self.masked_lanes(enabled, upper, |t, l| {
            let col = t.opk(op::BITWISE_AND, l, 15);
            let first = t.testk(op::U_LESS_THAN, col, 8);
            let table = t.selk(first, cols[0], cols[1]);
            let low = t.opk(op::BITWISE_AND, col, 7);
            let shift = t.opk(op::SHIFT_LEFT_LOGICAL, low, 2);
            let packed = t.op(op::SHIFT_RIGHT_LOGICAL, table, shift);
            let index = t.opk(op::BITWISE_AND, packed, 15);
            let row = t.opk(op::BITWISE_AND, l, !15);
            let src = t.op(op::BITWISE_OR, row, index);
            let one = t.cu(1);
            let bit = t.op(op::SHIFT_LEFT_LOGICAL, one, col);
            let ok = t.opk(op::BITWISE_AND, bit, valid);
            let mut fetch = t.nz(ok);
            if !fi {
                let active = t.source_active(exec, src);
                fetch = t.and_b(fetch, active);
            }
            if let Some((from, to, ok)) = relative {
                let bits = t.selk(ok, 0, super::fault::VGPR);
                t.fault(bits);
                return t.when(ok, |t| {
                    let source = t.indexed_ptr(from, src);
                    let value = t.ld(source);
                    let fallback = if bound {
                        zero
                    } else {
                        let dest = t.indexed_ptr(to, l);
                        t.ld(dest)
                    };
                    let value = t.sel(fetch, value, fallback);
                    let p = t.staged_lane(l);
                    t.st(p, value);
                    Ok(())
                });
            }
            let x = t.vreg(a, src);
            let x = t.sel(fetch, x, zero);
            let y = if unary { zero } else { t.vreg(b, l) };
            let old = t.vreg(d, l);
            let mask = if i.name() == "V_CNDMASK_B32" {
                let lo = t.sreg(VCC_LO);
                let hi = t.sreg(VCC_LO + 1);
                t.lane_word(lo, hi, l)
            } else {
                zero
            };
            let value = t.vvalue(i, &[x, y], l, old, mask)?;
            let value = if bound {
                value
            } else {
                t.sel(fetch, value, old)
            };
            let p = t.staged_lane(l);
            t.st(p, value);
            Ok(())
        })?;
        self.masked_lanes(enabled, upper, |t, l| {
            let p = t.staged_lane(l);
            let r = t.ld(p);
            if let Some((_, to, ok)) = relative {
                return t.when(ok, |t| {
                    let dest = t.indexed_ptr(to, l);
                    t.st(dest, r);
                    Ok(())
                });
            }
            t.set_vreg(d, l, r);
            Ok(())
        })
    }

    /// RDNA VOP3 888: OP_SEL=2 selects BOUND_CTRL with fetch-inactive off.
    fn permlanex16(&mut self, i: &Inst) -> Res<()> {
        if (!self.kat && self.waves.is_none())
            || self.vfield(i, "OP_SEL")? != 2
            || ["CLAMP", "ABS", "NEG", "OMOD"]
                .iter()
                .any(|f| i.field(f) != Some(0))
        {
            return unsupported(i, "wave with OP_SEL=2 and no modifiers required");
        }
        let a = self.vfield(i, "SRC0")?;
        if a < 256 {
            return unsupported(i, "source must be a VGPR");
        }
        let lo = self.scode32(i, self.vfield(i, "SRC1")?)?;
        let hi = self.scode32(i, self.vfield(i, "SRC2")?)?;
        let exec = self.sreg(EXEC_LO);
        let zero = self.cu(0);
        let d = self.vfield(i, "VDST")?;
        self.lanes(exec, |t, l| {
            let high = t.opk(op::BITWISE_AND, l, 8);
            let high = t.nz(high);
            let selectors = t.sel(high, hi, lo);
            let idx = t.opk(op::BITWISE_AND, l, 7);
            let bits = t.opk(op::SHIFT_LEFT_LOGICAL, idx, 2);
            let nibble = t.op(op::SHIFT_RIGHT_LOGICAL, selectors, bits);
            let col = t.opk(op::BITWISE_AND, nibble, 15);
            let row = t.opk(op::BITWISE_AND, l, if t.wave64 { 48 } else { 16 });
            let other = t.opk(op::BITWISE_XOR, row, 16);
            let src = t.op(op::BITWISE_OR, other, col);
            let active = t.source_active(exec, src);
            let value = t.vreg(a - 256, src);
            let value = t.sel(active, value, zero);
            let p = t.staged_lane(l);
            t.st(p, value);
            Ok(())
        })?;
        self.lanes(exec, |t, l| {
            let p = t.staged_lane(l);
            let r = t.ld(p);
            t.set_vreg(d, l, r);
            Ok(())
        })
    }

    /// RDNA VOP3P: OP_SEL selects the low result's inputs; OP_SEL_HI
    /// and OP_SEL_HI_2 independently select the high result's inputs.
    /// Read both halves before writing an aliased destination.
    /// RDNA 2 §§6.2.1, 6.5, 6.7: NEG is a floating-point input modifier.
    /// Saturate integer arithmetic after the full multiply/add. Right
    /// shifts and min/max already fit. Native gfx1036 wave64 returns
    /// the low 16 bits for MUL_LO and LSHLREV even with CLAMP set:
    /// 2 * 65535 gives 65534 and 65535 << 2 gives 65532.
    fn packed_integer(&mut self, i: &Inst) -> Res<()> {
        if !matches!(i.isa, crate::Isa::Ps5 | crate::Isa::Gfx10_3)
            || i.op().opcode > 13
            || ["NEG", "NEG_HI"].iter().any(|f| i.field(f) != Some(0))
        {
            return unsupported(i, "floating-point NEG on packed integers");
        }
        let clamp = self.vfield(i, "CLAMP")? != 0;
        let name = i.name();
        let signed = name.ends_with("_I16");
        let lo = self.vfield(i, "OP_SEL")?;
        let hi = self.vfield(i, "OP_SEL_HI")? | self.vfield(i, "OP_SEL_HI_2")? << 2;
        let dst = self.vfield(i, "VDST")?;
        let mut args = Vec::new();
        for field in ["SRC0", "SRC1", "SRC2"].iter().take(
            if matches!(name, "V_PK_MAD_I16" | "V_PK_MAD_U16") {
                3
            } else {
                2
            },
        ) {
            args.push(self.vsrc(i, self.vfield(i, field)?)?);
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let mut halves = [0; 2];
            for (half, sel) in halves.iter_mut().zip([lo, hi]) {
                let mut x = [0; 3];
                for (n, &src) in args.iter().enumerate() {
                    let select = Subword::new(i, 4 + (sel >> n & 1))?;
                    x[n] = t.arg(
                        Arg {
                            src,
                            select,
                            sext: signed,
                            neg: false,
                            abs: false,
                        },
                        lane,
                    );
                }
                let [a, b, c] = x;
                *half = match name {
                    "V_PK_MAD_U16" | "V_PK_MAD_I16" => {
                        let mul = t.op(op::I_MUL, a, b);
                        t.op(op::I_ADD, mul, c)
                    }
                    "V_PK_MUL_LO_U16" => t.op(op::I_MUL, a, b),
                    "V_PK_ADD_I16" | "V_PK_ADD_U16" => t.op(op::I_ADD, a, b),
                    "V_PK_SUB_I16" | "V_PK_SUB_U16" => t.op(op::I_SUB, a, b),
                    "V_PK_MIN_I16" => t.ext(t.u32t, glsl::S_MIN, &[a, b]),
                    "V_PK_MIN_U16" => t.ext(t.u32t, glsl::U_MIN, &[a, b]),
                    "V_PK_MAX_I16" => t.ext(t.u32t, glsl::S_MAX, &[a, b]),
                    "V_PK_MAX_U16" => t.ext(t.u32t, glsl::U_MAX, &[a, b]),
                    "V_PK_LSHLREV_B16" | "V_PK_LSHRREV_B16" | "V_PK_ASHRREV_I16" => {
                        let shift = t.opk(op::BITWISE_AND, a, 15);
                        let code = match name {
                            "V_PK_LSHLREV_B16" => op::SHIFT_LEFT_LOGICAL,
                            "V_PK_LSHRREV_B16" => op::SHIFT_RIGHT_LOGICAL,
                            _ => op::SHIFT_RIGHT_ARITHMETIC,
                        };
                        t.op(code, b, shift)
                    }
                    _ => return unsupported(i, "packed integer opcode"),
                };
                if clamp {
                    *half = match name {
                        "V_PK_ADD_I16" | "V_PK_SUB_I16" | "V_PK_MAD_I16" => {
                            t.packed_channel("V_CVT_PK_I16_I32", *half)
                        }
                        "V_PK_ADD_U16" | "V_PK_MAD_U16" => {
                            t.packed_channel("V_CVT_PK_U16_U32", *half)
                        }
                        "V_PK_SUB_U16" => {
                            let zero = t.cu(0);
                            t.ext(t.u32t, glsl::S_MAX, &[*half, zero])
                        }
                        _ => *half,
                    };
                }
            }
            let low = t.opk(op::BITWISE_AND, halves[0], 65535);
            let high = t.opk(op::SHIFT_LEFT_LOGICAL, halves[1], 16);
            let packed = t.op(op::BITWISE_OR, low, high);
            t.set_vreg(dst, lane, packed);
            Ok(())
        })
    }

    fn half_source(&mut self, i: &Inst, code: u32) -> Res<Src> {
        const INLINE: [u32; 9] = [
            0x3800, 0xb800, 0x3c00, 0xbc00, 0x4000, 0xc000, 0x4400, 0xc400, 0x3118,
        ];
        match code {
            240..=248 => Ok(Src::Uniform(self.cu(INLINE[(code - 240) as usize]))),
            _ => self.vsrc(i, code),
        }
    }

    /// RDNA 2 VOP1 91–94, VOP3 forms. A binary16 value has fractional
    /// mantissa bits below bit 25 - exponent for biased exponents 15..24.
    /// gfx1036 quiets signaling NaNs only in IEEE mode.
    fn integral_half(&mut self, name: &str, value: u32) -> u32 {
        let zero = self.cu(0);
        let one = self.cu(1);
        let unit = self.cu(0x3c00);
        let sign = self.opk(op::BITWISE_AND, value, 0x8000);
        let mut mag = self.opk(op::BITWISE_AND, value, 0x7fff);
        if self.half_mode & 0x40 == 0 {
            let tiny = self.testk(op::U_LESS_THAN, mag, 0x400);
            mag = self.sel(tiny, zero, mag);
        }
        let exp = self.opk(op::SHIFT_RIGHT_LOGICAL, mag, 10);
        let large = self.testk(op::U_GREATER_THAN_EQUAL, exp, 25);
        let small = self.testk(op::U_LESS_THAN, exp, 15);
        let top = self.cu(25);
        let distance = self.op(op::I_SUB, top, exp);
        let shift = self.sel(large, zero, distance);
        let step = self.op(op::SHIFT_LEFT_LOGICAL, one, shift);
        let mask = self.opk(op::I_SUB, step, 1);
        let rem = self.op(op::BITWISE_AND, mag, mask);
        let rem = self.sel(small, mag, rem);
        let base = self.op(op::I_SUB, mag, rem);
        let mut result = match name {
            "V_TRUNC_F16" => base,
            "V_RNDNE_F16" => {
                let twice = self.opk(op::SHIFT_LEFT_LOGICAL, rem, 1);
                let tie = self.test(op::I_EQUAL, twice, step);
                let odd_bit = self.op(op::BITWISE_AND, base, step);
                let odd = self.testk(op::I_NOT_EQUAL, odd_bit, 0);
                let tie_up = self.and_b(tie, odd);
                let above = self.test(op::U_GREATER_THAN, twice, step);
                let up = self.or_b(above, tie_up);
                let next = self.op(op::I_ADD, base, step);
                let rounded = self.sel(up, next, base);
                let over_half = self.testk(op::U_GREATER_THAN, mag, 0x3800);
                let below_one = self.sel(over_half, unit, zero);
                self.sel(small, below_one, rounded)
            }
            _ => {
                let direction = if name == "V_FLOOR_F16" { 0x8000 } else { 0 };
                let away = self.testk(op::I_EQUAL, sign, direction);
                let fractional = self.testk(op::I_NOT_EQUAL, rem, 0);
                let up = self.and_b(away, fractional);
                let next = self.op(op::I_ADD, base, step);
                let next = self.sel(small, unit, next);
                self.sel(up, next, base)
            }
        };
        if self.ieee {
            let nan = self.testk(op::U_GREATER_THAN, mag, 0x7c00);
            let quiet = self.opk(op::BITWISE_OR, mag, 0x200);
            result = self.sel(nan, quiet, result);
        }
        self.op(op::BITWISE_OR, sign, result)
    }

    /// RDNA 2 §6.2.2: output scaling precedes saturation. A nonzero
    /// rounded integer is normal even after division by two.
    fn modify_integral_half(&mut self, v: u32, scale: u32, clamp: bool) -> u32 {
        let mut result = v;
        let zero = self.cu(0);
        let mag = self.opk(op::BITWISE_AND, v, 0x7fff);
        if !self.ieee && self.half_mode & 0x80 == 0 && scale != 0 {
            let delta = if scale == 3 {
                0u32.wrapping_sub(1024)
            } else {
                scale << 10
            };
            let scaled = self.opk(op::I_ADD, mag, delta);
            let inf = self.cu(0x7c00);
            let limited = self.ext(self.u32t, glsl::U_MIN, &[scaled, inf]);
            let sign = self.opk(op::BITWISE_AND, v, 0x8000);
            let signed = self.op(op::BITWISE_OR, sign, limited);
            let special = self.testk(op::U_GREATER_THAN_EQUAL, mag, 0x7c00);
            let nonzero = self.sel(special, v, signed);
            let is_zero = self.testk(op::I_EQUAL, mag, 0);
            result = self.sel(is_zero, zero, nonzero);
        }
        if clamp {
            let one = self.cu(0x3c00);
            let upper = self.ext(self.u32t, glsl::U_MIN, &[result, one]);
            let negative = self.testk(op::U_GREATER_THAN, result, 0x7fff);
            let saturated = self.sel(negative, zero, upper);
            let nan = self.testk(op::U_GREATER_THAN, mag, 0x7c00);
            let on_nan = if self.dx10_clamp == Some(true) {
                zero
            } else {
                v
            };
            result = self.sel(nan, on_nan, saturated);
        }
        result
    }

    fn round_half(&mut self, i: &Inst) -> Res<()> {
        let clamp = self.vfield(i, "CLAMP")? != 0;
        if clamp && self.dx10_clamp.is_none() {
            return unsupported(i, "unknown DX10_CLAMP");
        }
        let scale = self.vfield(i, "OMOD")?;
        let abs = self.vfield(i, "ABS")?;
        let neg = self.vfield(i, "NEG")?;
        if abs | neg > 1 || self.vfield(i, "OP_SEL")? != 0 {
            return unsupported(i, "reserved VOP1 modifiers");
        }
        let word = Subword::new(i, 4)?;
        let arg = Arg {
            src: self.half_source(i, self.vfield(i, "SRC0")?)?,
            select: word,
            sext: false,
            abs: false,
            neg: false,
        };
        let dst = self.vfield(i, "VDST")?;
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let raw = t.arg(arg, lane);
            let magnitude = t.opk(op::BITWISE_AND, raw, !(abs << 15));
            let value = t.opk(op::BITWISE_XOR, magnitude, neg << 15);
            let rounded = t.integral_half(i.name(), value);
            let result = t.modify_integral_half(rounded, scale, clamp);
            word.store(t, dst, lane, result, 2);
            Ok(())
        })
    }

    /// RDNA 2 VOP3 opcode 785 concatenates halfwords, without FP conversion.
    /// gfx1036 preserves literal high bits, NaN payloads and signed zero.
    fn pack_f16(&mut self, i: &Inst) -> Res<()> {
        let sel = self.vfield(i, "OP_SEL")?;
        let abs = self.vfield(i, "ABS")?;
        let neg = self.vfield(i, "NEG")?;
        let dst = self.vfield(i, "VDST")?;
        if sel | abs | neg > 3 || self.vfield(i, "CLAMP")? | self.vfield(i, "OMOD")? != 0 {
            return unsupported(i, "reserved pack modifiers");
        }
        let mut args = Vec::new();
        for (k, field) in ["SRC0", "SRC1"].into_iter().enumerate() {
            let code = self.vfield(i, field)?;
            let src = self.half_source(i, code)?;
            args.push(Arg {
                src,
                select: Subword::new(i, 4 + (sel >> k & 1))?,
                sext: false,
                abs: false,
                neg: false,
            });
        }
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let lo = t.arg(args[0], lane);
            let hi = t.arg(args[1], lane);
            let shifted = t.opk(op::SHIFT_LEFT_LOGICAL, hi, 16);
            let packed = t.op(op::BITWISE_OR, lo, shifted);
            let signs = |bits: u32| (bits & 1) << 15 | (bits & 2) << 30;
            let cleared = t.opk(op::BITWISE_AND, packed, !signs(abs));
            let result = t.opk(op::BITWISE_XOR, cleared, signs(neg));
            t.set_vreg(dst, lane, result);
            Ok(())
        })
    }

    pub(super) fn valu(&mut self, i: &Inst) -> Res<()> {
        self.valu_inner(i, false)
    }

    fn valu_inner(&mut self, i: &Inst, measured_mul: bool) -> Res<()> {
        if self.combined_sampler
            && self.stage == super::Stage::Pixel
            && self.projected_masks
            && self.snapshot_rcp
            && self.half_mode == 0xc0
            && self.flush
            && !self.ieee
            && sampled_sdwa::unary(i)
        {
            return self.sampled_unary(i);
        }
        if i.name() == "V_FRACT_F32" {
            self.check_fract(i)?;
        }
        if i.name() == "V_SQRT_F32" {
            return self.sqrt(i);
        }
        if i.name() == "V_RSQ_F32" {
            return self.rsq(i);
        }
        if self.gfx_trig && matches!(i.name(), "V_SIN_F32" | "V_COS_F32") {
            return self.graphics_trig(i);
        }
        if i.name() == "V_COS_F32" {
            return self.cos(i);
        }
        if let Some(op) = double::arithmetic::Op::decode(i) {
            return self.lower_double_arithmetic(i, op);
        }
        if double::accepts(i) {
            if matches!(i.name(), "V_MIN_F64" | "V_MAX_F64") {
                return self.lower_double_extreme(i);
            }
            return self.unary_double(i);
        }
        if self.snapshot_rcp && i.name() == "V_FMA_MIX_F32" {
            return self.pixel_mix(i);
        }
        if half::convert::accepts(i)
            || self.combined_sampler
                && self.projected_masks
                && self.half_mode == 0xc0
                && half::convert::compact_expand(i)
        {
            return self.convert_half(i);
        }
        if half::packed_half(i) {
            return self.packed_half(i);
        }
        if half::accepts(i) {
            return self.arithmetic_half(i);
        }
        if half_round(i) {
            return self.round_half(i);
        }
        if i.isa == crate::Isa::Ps5 && i.name() == "V_PACK_B32_F16" {
            return self.pack_f16(i);
        }
        if matches!(i.encoding().name, "ENC_VOP3P" | "VOP3P_INST_LITERAL") {
            return self.packed_integer(i);
        }
        let name = i.name();
        let enc = i.encoding().name;
        let vop3 = enc.contains("VOP3");
        let sdwa = enc.contains("SDWA");
        let get = |f: &str| i.field(f).unwrap_or(0);
        let (abs, neg) = (get("ABS"), get("NEG"));
        if name == "V_PERMLANEX16_B32" {
            return self.permlanex16(i);
        }
        if let Some(d) = super::ps5_zero_ballot(i) {
            if d == NULL {
                return Ok(());
            }
            if d > 127 || (self.wide_ballot && (d == 124 || !d.is_multiple_of(2))) {
                return unsupported(i, "invalid scalar mask destination");
            }
            let zero = self.cu(0);
            self.set_sreg(d, zero);
            if self.wide_ballot {
                self.set_sreg(d + 1, zero);
            }
            return Ok(());
        }
        let wide_shift = matches!(name, "V_LSHLREV_B64" | "V_LSHRREV_B64" | "V_ASHRREV_I64");
        let rdna = matches!(i.isa, crate::Isa::Ps5 | crate::Isa::Gfx10_3);
        let half_result = rdna
            && matches!(
                name,
                "V_ADD_NC_U16"
                    | "V_ADD_NC_I16"
                    | "V_SUB_NC_U16"
                    | "V_SUB_NC_I16"
                    | "V_MUL_LO_U16"
                    | "V_LSHLREV_B16"
                    | "V_LSHRREV_B16"
                    | "V_ASHRREV_I16"
                    | "V_MAX_U16"
                    | "V_MAX_I16"
                    | "V_MIN_U16"
                    | "V_MIN_I16"
                    | "V_MAD_I16"
                    | "V_MAD_U16"
                    | "V_MIN3_I16"
                    | "V_MIN3_U16"
                    | "V_MAX3_I16"
                    | "V_MAX3_U16"
                    | "V_MED3_I16"
                    | "V_MED3_U16"
            );
        let half_mad = rdna && matches!(name, "V_MAD_U32_U16" | "V_MAD_I32_I16");
        let narrow_compare = compare::accepts(i)
            && (self.kat
                || self.projected_masks
                || (self.waves.is_some() && self.stage == super::Stage::Compute));
        if narrow_compare && sdwa && (get("SRC0_SEL") < 4 || get("SRC1_SEL") < 4) {
            return unsupported(i, "unverified SDWA byte compare");
        }
        let float_compare = narrow_compare && name.contains("_F");
        let half_cmp = narrow_compare && !float_compare;
        let checked = self.wave_result_mode(i);
        let saturated = checked && wave_integer::saturation(i);
        let selected = checked && vop3 && wave_integer::selected(i, get("OP_SEL"));
        if (half_result || half_mad)
            && (!vop3
                || !selected && !matches!(get("OP_SEL"), 0 | 8)
                || abs | neg | get("OMOD") != 0
                || !saturated && get("CLAMP") != 0)
        {
            return unsupported(i, "16-bit integer modifiers");
        }
        if vop3 && !half_result && !selected && get("OP_SEL") != 0 {
            return unsupported(i, "OP_SEL");
        }
        if self.wave_forms
            && !measured_mul
            && name == "V_MUL_F32"
            && get("OMOD") | get("CLAMP") != 0
        {
            return unsupported(i, "modified MUL needs pre-round underflow proof");
        }
        let wave_mad = self.wave_forms
            && name == "V_MAD_F32"
            && abs == 0
            && matches!(
                (enc, neg, get("CLAMP"), get("OMOD")),
                ("VOP3_INST_LITERAL", 0, 1, 0)
                    | ("ENC_VOP3", 0 | 1 | 4, 1, 0)
                    | ("ENC_VOP3", 0, 0, 3)
            );
        let ternary_clamp =
            self.wave_result_mode(i) && get("CLAMP") != 0 && sampled_float_ternary(i);
        let sampled_ternary = ternary_clamp
            || wave_mad
            || self.stage == super::Stage::Pixel
                && i.isa == crate::Isa::Ps5
                && self.combined_sampler
                && self.projected_masks
                && self.flush
                && !self.ieee
                && !self.output_denorm
                && sampled_float_ternary(i);
        let mad_double = vop3
            && matches!(name, "V_MAD_F32" | "V_MAC_F32")
            && get("OMOD") == 1
            && abs == 0
            && neg == 0;
        if matches!(name, "V_MAC_F32" | "V_MAD_F32" | "V_CVT_PKRTZ_F16_F32")
            && get("OMOD") != 0
            && !mad_double
            && !sampled_ternary
        {
            return unsupported(i, "OMOD");
        }
        let is_cmp = name.starts_with("V_CMP");
        let destination = sdwa && !is_cmp;
        let bits = i.raw[1];
        let (dst, unused) = if destination {
            match Subword::sdwa_destination(i, self.wave_math.is_some()) {
                Ok(parts) => parts,
                Err(why) => return unsupported(i, why),
            }
        } else {
            (Subword::new(i, 6)?, 0)
        };
        if self.flush && !self.ieee && vop3 && get("OMOD") != 0 && !mad_double && !sampled_ternary {
            return unsupported(i, "VOP3 OMOD");
        }
        let saturating_add = name == "V_ADD_NC_U32" && get("CLAMP") != 0;
        let wave_extrema = self.wave_forms
            && enc == "VOP2_VOP_SDWA"
            && matches!(name, "V_MAX_F32" | "V_MIN_F32")
            && bits & 0x7f7f_ff00 == 0x0606_2600;
        let sdwa_clamp = super::ps5_compute_sdwa_clamp(i)
            && self.stage == super::Stage::Compute
            && self.flush
            && !self.ieee
            && !self.output_denorm
            && self.compute_sdwa_dx10_clamp.is_some();
        let pixel_clamp = self.stage == super::Stage::Pixel
            && i.isa == crate::Isa::Ps5
            && self.flush
            && !self.ieee
            && !self.output_denorm
            && self.dx10_clamp.is_some();
        let pixel_sdwa = pixel_clamp
            && (super::ps5_pixel_sdwa_clamp(i)
                || self.projected_masks
                    && self.planes
                    && (super::tx::discard::lod_sub(i)
                        || super::tx::discard::clamped_vcc_sub(i)
                        || super::tx::discard::clamped_scalar_sub(i)));
        let modified_sdwa = self.combined_sampler
            && self.projected_masks
            && self.snapshot_rcp
            && self.flush
            && !self.ieee
            && !self.output_denorm
            && !pixel_sdwa
            && (get("CLAMP") == 0 || pixel_clamp)
            && sampled_sdwa::modified(i);
        let modified_sdwa = modified_sdwa || measured_mul;
        let sdwa_double = !modified_sdwa
            && i.isa == crate::Isa::Ps5
            && (self.stage == super::Stage::Compute || self.wide_snapshot.is_some())
            && self.flush
            && !self.ieee
            && !self.output_denorm
            && enc == "VOP2_VOP_SDWA"
            && name == "V_MUL_F32"
            && bits & 0xffff_ff00 == 0x0606_4600;
        let half_scale = !modified_sdwa
            && self.flush
            && !self.ieee
            && destination
            && matches!(name, "V_ADD_F32" | "V_SUB_F32")
            && get("OMOD") == 3;
        if destination
            && !modified_sdwa
            && ((get("OMOD") != 0 && !half_scale && !sdwa_double)
                || (get("CLAMP") != 0
                    && !saturating_add
                    && !sdwa_clamp
                    && !pixel_sdwa
                    && !wave_extrema))
        {
            return unsupported(i, "reserved SDWA destination or CLAMP/OMOD");
        }
        let integer_pack =
            i.isa == crate::Isa::Ps5 && matches!(name, "V_CVT_PK_U16_U32" | "V_CVT_PK_I16_I32");
        if integer_pack && get("OMOD") != 0 {
            return unsupported(i, "OMOD on packed integers");
        }
        let sampled_clamp = pixel_clamp && sampled_ternary && get("CLAMP") != 0;
        let mad_clamp = vop3
            && (name == "V_MAC_F32"
                || pixel_clamp
                    && name == "V_MAD_F32"
                    && matches!(enc, "ENC_VOP3" | "VOP3_INST_LITERAL"))
            && get("CLAMP") != 0
            && neg | get("OMOD") == 0
            && (abs == 0
                || self.depth_center
                    && pixel_clamp
                    && self.dx10_clamp == Some(true)
                    && enc == "ENC_VOP3"
                    && name == "V_MAC_F32"
                    && abs == 1)
            && self.flush
            && !self.ieee
            && self.dx10_clamp.is_some();
        let mac_neg =
            pixel_clamp && self.combined_sampler && self.projected_masks && sampled_negated_mac(i);
        let wave_clamp = ternary_clamp || wave_extrema || wave_mad && get("CLAMP") != 0;
        let unit_clamp = mad_clamp || sampled_clamp || mac_neg || wave_clamp;
        if vop3
            && get("CLAMP") != 0
            && !is_cmp
            && !saturating_add
            && !saturated
            && !integer_pack
            && !unit_clamp
        {
            return unsupported(i, "CLAMP");
        }
        match name {
            "V_NOP" => return Ok(()),
            "V_SWAP_B32" => {
                let src = self.vfield(i, "SRC0")?;
                if enc != "ENC_VOP1" || src < 256 {
                    return unsupported(i, "swap requires two plain VGPRs");
                }
                let dst = self.vfield(i, "VDST")?;
                let exec = self.sreg(EXEC_LO);
                return self.lanes(exec, |t, lane| {
                    let a = t.vreg(dst, lane);
                    let b = t.vreg(src - 256, lane);
                    t.set_vreg(dst, lane, b);
                    t.set_vreg(src - 256, lane, a);
                    Ok(())
                });
            }
            "V_MOVRELD_B32" | "V_MOVRELS_B32" | "V_MOVRELSD_B32" => {
                if (sdwa && (i.isa != crate::Isa::Ps5 || !Self::dword_input(i)))
                    || abs != 0
                    || neg != 0
                    || get("OMOD") != 0
                {
                    return unsupported(i, "relative modifiers");
                }
                return self.relative_move(i);
            }
            "V_READFIRSTLANE_B32" | "V_READLANE_B32" | "V_WRITELANE_B32" => {
                return self.lane_access(i);
            }
            _ => {}
        }
        let float_mods = name.contains("_F32") || name == "V_MOV_B32" || name == "V_CNDMASK_B32";
        let carry = name.contains("_CO_");
        let mut args = Vec::new();
        let mut mask_src = None;
        let mut scalar_inputs = Vec::new();
        for o in i.op().operands.iter().filter(|o| o.input) {
            let Some(f) = o.field else {
                continue;
            };
            let code = self.vfield(i, f)?;
            if o.format == "NUM_M64" {
                mask_src = Some(code);
                continue;
            }
            let controls = if sdwa {
                let shift = if f == "VSRC0" { 16 } else { 24 };
                (bits >> shift) & 255
            } else {
                6
            };
            let wide = o.bits == 64
                && (is_cmp && matches!(o.format, "NUM_I64" | "NUM_U64")
                    || float_compare
                    || wide_shift);
            let src = match f {
                _ if wide && sdwa => return unsupported(i, "wide SDWA"),
                _ if wide && (f == "VSRC1" || code >= 256) => {
                    let n = code & 255;
                    if n == 255 {
                        return unsupported(i, "VGPR pair crosses register file");
                    }
                    Src::Pair(n)
                }
                _ if wide && float_compare && code == 255 => {
                    let lit = self.vfield(i, "LITERAL")?;
                    Src::Uniform(self.cu64(u64::from(lit) << 32))
                }
                _ if wide => Src::Uniform(self.scode64(i, code, o.format == "NUM_I64")?),
                _ if sdwa && controls & 128 == 0 => Src::Vgpr(code),
                _ if sdwa
                    && float_compare
                    && o.format == "NUM_F16"
                    && matches!(code, 240..=248)
                    && !(f == "VSRC1" && name.contains("_CLASS_")) =>
                {
                    if controls & 7 == 5 {
                        return unsupported(i, "upper half of SDWA inline");
                    }
                    self.half_source(i, code)?
                }
                _ if sdwa => Src::Uniform(self.scode32(i, code)?),
                "LITERAL" => Src::Uniform(self.cu(code)),
                "VSRC1" => Src::Vgpr(code),
                "SRC0" | "SRC1" if o.format == "NUM_F16" && float_compare => {
                    self.half_source(i, code)?
                }
                _ => self.vsrc(i, code)?,
            };
            if self.wave64 && matches!(src, Src::Uniform(_)) && f != "LITERAL" {
                scalar_inputs.push(code);
                if wide {
                    scalar_inputs.push(code + 1);
                }
            }
            let k = match f {
                "SRC0" => Some(0),
                "SRC1" => Some(1),
                "SRC2" => Some(2),
                _ => None,
            };
            let (a, n) = match k {
                _ if sdwa => (controls & 32 != 0, controls & 16 != 0),
                Some(k) if vop3 => (abs >> k & 1 == 1, neg >> k & 1 == 1),
                _ => (false, false),
            };
            let float = o.format == "NUM_F32" || (float_mods && o.format == "NUM_B32");
            if (a || n) && !float && !float_compare {
                return unsupported(i, "ABS or NEG on an integer operand");
            }
            args.push(Arg {
                src,
                select: Subword::new(i, controls & 7)?,
                sext: controls & 8 != 0,
                abs: a && !float_compare,
                neg: n && !float_compare,
            });
        }
        let exec = self.sreg(EXEC_LO);
        let uses_mask = name == "V_CNDMASK_B32" || name.contains("_CO_CI_");
        let mask = if uses_mask {
            match mask_src {
                Some(c) => self.scode32(i, c)?,
                None => self.sreg(VCC_LO),
            }
        } else {
            self.cu(0)
        };
        let out = if is_cmp {
            let rest = name
                .strip_prefix("V_CMPX_")
                .or_else(|| name.strip_prefix("V_CMP_"))
                .unwrap_or("");
            let Some((_, ty)) = rest.rsplit_once('_') else {
                return unsupported(i, "compare");
            };
            if !narrow_compare && !matches!(ty, "F32" | "I32" | "U32" | "I64" | "U64") {
                return unsupported(i, "unsupported compare width");
            }
            Out::Mask(if name.starts_with("V_CMPX") {
                EXEC_LO
            } else if sdwa && get("SD") != 0 {
                self.vfield(i, "SDST")?
            } else if vop3 {
                self.vfield(i, "VDST")?
            } else {
                VCC_LO
            })
        } else if carry {
            Out::Carry(if vop3 {
                self.vfield(i, "SDST")?
            } else {
                VCC_LO
            })
        } else {
            Out::Value
        };
        if self.stage == super::Stage::Pixel
            && self.half_mode == 0xc0
            && self.flush
            && !self.ieee
            && self.projected_masks
            && self.combined_sampler
            && self.wide_ballot
            && sdwa
            && let Out::Mask(d) = out
            && d == VCC_LO
            && bits & 0x8000_0000 != 0
            && matches!(i.raw[0] >> 9 & 255, 106 | 107)
            && let Err(reason) = sampled_sdwa_alias(i, d, self.wide_ballot)
        {
            return unsupported(i, reason);
        }
        if self.wave64
            && let Out::Mask(d) | Out::Carry(d) = out
            && d != NULL
        {
            if d > EXEC_LO || d == 124 || !d.is_multiple_of(2) {
                return unsupported(i, "invalid wave64 mask destination");
            }
            let alias = scalar_inputs.contains(&d)
                || scalar_inputs.contains(&(d + 1))
                || (d == VCC_LO && scalar_inputs.contains(&251))
                || (d == EXEC_LO && scalar_inputs.contains(&252));
            let sdwa_vcc = self.stage == super::Stage::Compute
                && self.flush
                && !self.ieee
                && ps5_sdwa_vcc_alias(i, d, &scalar_inputs);
            let pixel_eq = self.stage == super::Stage::Pixel
                && self.discard_ballots
                && self.half_mode == 0xc0
                && self.flush
                && !self.ieee
                && pixel_eq_alias(i);
            let wave_neq = self.wave_forms && sampled_sdwa_alias(i, d, self.wave64).is_ok();
            if alias
                && !sdwa_vcc
                && !pixel_eq
                && !wave_neq
                && !measured_alias(i, d, &scalar_inputs, &args)
                && !compare_alias::accepts(self, i, d)
            {
                return unsupported(i, "wave64 overlap between scalar source and mask output");
            }
        }
        let upper = if self.wave64 && uses_mask {
            let c = mask_src.unwrap_or(VCC_LO);
            if c < 128 && c != NULL && (!c.is_multiple_of(2) || c == 124) {
                return unsupported(i, "invalid wave64 mask source");
            }
            let pair = self.scode64(i, c, false)?;
            self.hi(pair)
        } else {
            mask
        };
        let vdst = if is_cmp { 0 } else { self.vfield(i, "VDST")? };
        let acc = self.var(0);
        let zero = self.cu(0);
        self.st(acc, zero);
        let high = (self.wave64 && !matches!(out, Out::Value)).then(|| {
            let h = self.var(0);
            self.st(h, zero);
            h
        });
        self.lanes(exec, |t, lane| {
            let mask = if uses_mask {
                t.lane_word(mask, upper, lane)
            } else {
                mask
            };
            let x: Vec<u32> = args.iter().map(|&a| t.arg(a, lane)).collect();
            let bit = match out {
                Out::Value if half_result || half_mad => {
                    let sel = get("OP_SEL");
                    let signed = name.ends_with("_I16");
                    let a = t.short_arg(x[0], sel, signed);
                    let b = t.short_arg(x[1], sel >> 1, signed);
                    let value = match name {
                        "V_SUB_NC_U16" | "V_SUB_NC_I16" => t.op(op::I_SUB, a, b),
                        "V_MUL_LO_U16" => t.op(op::I_MUL, a, b),
                        "V_LSHLREV_B16" | "V_LSHRREV_B16" | "V_ASHRREV_I16" => {
                            let shift = t.opk(op::BITWISE_AND, a, 15);
                            let opcode = match name {
                                "V_LSHLREV_B16" => op::SHIFT_LEFT_LOGICAL,
                                "V_LSHRREV_B16" => op::SHIFT_RIGHT_LOGICAL,
                                _ => op::SHIFT_RIGHT_ARITHMETIC,
                            };
                            t.op(opcode, b, shift)
                        }
                        "V_MAX_U16" => t.ext(t.u32t, glsl::U_MAX, &[a, b]),
                        "V_MAX_I16" => t.ext(t.u32t, glsl::S_MAX, &[a, b]),
                        "V_MIN_U16" => t.ext(t.u32t, glsl::U_MIN, &[a, b]),
                        "V_MIN_I16" => t.ext(t.u32t, glsl::S_MIN, &[a, b]),
                        "V_MIN3_I16" | "V_MIN3_U16" | "V_MAX3_I16" | "V_MAX3_U16"
                        | "V_MED3_I16" | "V_MED3_U16" => {
                            let c = t.short_arg(x[2], sel >> 2, signed);
                            let (min, max) = if signed {
                                (glsl::S_MIN, glsl::S_MAX)
                            } else {
                                (glsl::U_MIN, glsl::U_MAX)
                            };
                            let lo = t.ext(t.u32t, min, &[a, b]);
                            let hi = t.ext(t.u32t, max, &[a, b]);
                            if name.starts_with("V_MIN3") {
                                t.ext(t.u32t, min, &[lo, c])
                            } else if name.starts_with("V_MAX3") {
                                t.ext(t.u32t, max, &[hi, c])
                            } else {
                                let bounded = t.ext(t.u32t, min, &[hi, c]);
                                t.ext(t.u32t, max, &[lo, bounded])
                            }
                        }
                        "V_MAD_I16" | "V_MAD_U16" | "V_MAD_U32_U16" | "V_MAD_I32_I16" => {
                            let product = t.op(op::I_MUL, a, b);
                            let addend = if half_result && (saturated || sel & 4 != 0) {
                                t.short_arg(x[2], sel >> 2, signed)
                            } else {
                                x[2]
                            };
                            t.op(op::I_ADD, product, addend)
                        }
                        _ => t.op(op::I_ADD, a, b),
                    };
                    if half_result {
                        let value = if saturated {
                            t.saturate_short(name, value)
                        } else {
                            value
                        };
                        Subword::new(i, 4 + (sel >> 3))?.store(t, vdst, lane, value, 2);
                    } else {
                        t.set_vreg(vdst, lane, value);
                    }
                    None
                }
                Out::Value if wide_shift => {
                    if vdst == 255 {
                        return unsupported(i, "VGPR pair crosses register file");
                    }
                    let sh = t.opk(op::BITWISE_AND, x[0], 63);
                    let sh = t.zext(sh);
                    let opcode = match name {
                        "V_LSHLREV_B64" => op::SHIFT_LEFT_LOGICAL,
                        "V_LSHRREV_B64" => op::SHIFT_RIGHT_LOGICAL,
                        _ => op::SHIFT_RIGHT_ARITHMETIC,
                    };
                    let r = t.op64(opcode, x[1], sh);
                    let lo = t.lo(r);
                    let hi = t.hi(r);
                    t.set_vreg(vdst, lane, lo);
                    t.set_vreg(vdst + 1, lane, hi);
                    None
                }
                Out::Value => {
                    let d = if matches!(name, "V_FMAC_F32" | "V_FMAC_LEGACY_F32" | "V_MAC_F32") {
                        t.vreg(vdst, lane)
                    } else {
                        zero
                    };
                    let mut r = if measured_mul {
                        t.wave_product(x[0], x[1])
                    } else if sdwa_clamp
                        || sdwa_double
                        || pixel_sdwa && name != "V_MAX_F32"
                        || modified_sdwa && matches!(i.op().opcode, 3..=5 | 8)
                    {
                        let a = t.flush_bits(x[0]);
                        let b = t.flush_bits(x[1]);
                        let opcode = match name {
                            "V_ADD_F32" => op::F_ADD,
                            "V_SUB_F32" | "V_SUBREV_F32" => op::F_SUB,
                            _ => op::F_MUL,
                        };
                        let result = if name == "V_SUBREV_F32" {
                            t.farith(opcode, b, a)
                        } else {
                            t.farith(opcode, a, b)
                        };
                        let result = t.flush_bits(result);
                        let invalid = t.is_nan(result);
                        let nan = t.cu(0xffc0_0000);
                        let result = t.sel(invalid, nan, result);
                        let b_nan = t.is_nan(b);
                        let result = t.sel(b_nan, b, result);
                        let a_nan = t.is_nan(a);
                        t.sel(a_nan, a, result)
                    } else {
                        t.vvalue(i, &x, lane, d, mask)?
                    };
                    if saturated {
                        r = t.saturate_signed(name == "V_SUB_NC_I32", x[0], x[1], r);
                    }
                    if saturating_add {
                        let overflow = t.test(op::U_LESS_THAN, r, x[0]);
                        let max = t.cu(u32::MAX);
                        r = t.sel(overflow, max, r);
                    }
                    if mad_double && !t.ieee && !t.output_denorm {
                        r = t.double_mad_result(r);
                    } else if (sampled_ternary || modified_sdwa) && get("OMOD") != 0 {
                        r = t.sampled_scale(r, get("OMOD"));
                    }
                    if unit_clamp || sdwa_clamp || pixel_sdwa || modified_sdwa && get("CLAMP") != 0
                    {
                        let dx10 = if measured_mul {
                            Some(true)
                        } else if sdwa_clamp || wave_clamp {
                            t.compute_sdwa_dx10_clamp
                        } else {
                            t.dx10_clamp
                        };
                        r = t.unit_clamp(r, dx10 == Some(true));
                    }
                    if sdwa_double {
                        let minus_zero = t.testk(op::I_EQUAL, r, 0x8000_0000);
                        let value = t.sel(minus_zero, zero, r);
                        let two = t.cu(0x4000_0000);
                        let scaled = t.farith(op::F_MUL, value, two);
                        let nan = t.is_nan(value);
                        r = t.sel(nan, value, scaled);
                    }
                    if half_scale {
                        let half = t.cu(0x3f00_0000);
                        r = t.farith(op::F_MUL, r, half);
                        let minus_zero = t.testk(op::I_EQUAL, r, 0x8000_0000);
                        r = t.sel(minus_zero, zero, r);
                    }
                    dst.store(t, vdst, lane, r, unused);
                    None
                }
                Out::Mask(_) => {
                    let rest = name
                        .strip_prefix("V_CMPX_")
                        .or_else(|| name.strip_prefix("V_CMP_"))
                        .unwrap_or("");
                    let (cmp, ty) = rest.rsplit_once('_').unwrap_or(("", ""));
                    if x.len() < 2 {
                        return unsupported(i, "operands");
                    }
                    if float_compare {
                        Some(t.compare_float(i, cmp, ty == "F16", &x)?)
                    } else if half_cmp {
                        let half = Subword::new(i, 4)?;
                        let signed = ty == "I16";
                        let a = half.extract(t, x[0], signed);
                        let b = half.extract(t, x[1], signed);
                        Some(t.vcmp(i, cmp, if signed { "I32" } else { "U32" }, &[a, b])?)
                    } else {
                        Some(t.vcmp(i, cmp, ty, &x)?)
                    }
                }
                Out::Carry(_) => {
                    let index = t.bit_index(lane);
                    let s = t.op(op::SHIFT_RIGHT_LOGICAL, mask, index);
                    let cin = t.opk(op::BITWISE_AND, s, 1);
                    let (r, c) = t.vcarry(i, &x, cin)?;
                    dst.store(t, vdst, lane, r, unused);
                    Some(c)
                }
            };
            if let Some(b) = bit {
                t.accumulate_bit(acc, high, zero, lane, b);
            }
            Ok(())
        })?;
        match out {
            Out::Value => {}
            Out::Mask(d) | Out::Carry(d) => {
                let m = self.ld(acc);
                if d != NULL && d > 127 {
                    return unsupported(i, "scalar destination");
                }
                self.set_sreg(d, m);
                if let Some(h) = high
                    && d != NULL
                {
                    let hi = self.ld(h);
                    self.set_sreg(d + 1, hi);
                }
            }
        }
        Ok(())
    }
}
