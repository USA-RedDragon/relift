//! The SPU's single-precision extended-range arithmetic (SPU ISA 1.2,
//! section 9.1, pages 195 to 196): the pure intrinsic [`FEXT`] that the
//! model's cut `FpExt` calls once per word slot. It holds the exact result
//! and its one rounding; the slot loop, the compares and the FPSCR are in
//! `cpus/spu/sail/fp.sail`.
//!
//! The rules (section 9.1 and each instruction's page):
//! - an operand with a zero exponent is zero, whatever its fraction (a
//!   denormal is treated as zero); an exponent of 255 is an ordinary
//!   normal number (no infinity or NaN), so the largest magnitude, Smax,
//!   is `(2 - 2^-23) * 2^128`;
//! - the exact result (a product is exact and not subject to limits on its
//!   range, pages 208 to 213) is truncated toward zero once;
//! - a result above Smax in magnitude saturates to Smax with its sign
//!   (OVF), one below Smin = `2^-126` in magnitude becomes +0 (UNF), and a
//!   zero result is always +0;
//! - DIFF is set when an operand has exponent 255 or a zero exponent with a
//!   nonzero fraction, when the result has exponent 255, or on underflow.
//!
//! The conversions: `csflt` and `cuflt` (pages 220 and 222) convert the
//! integer exactly, divide it by `2^scale` and round it like an arithmetic
//! result; `cflts` and `cfltu` (pages 221 and 223) multiply by `2^scale`,
//! truncate toward zero (the only single-precision rounding mode) and
//! saturate, and set no flags (table 9-2). The scale is `155 - I8` and
//! `173 - I8`. At the I8 values the ISA calls undefined (a scale outside 0
//! to 127) the console (probe 2) computes the same formula with the
//! scale as a signed number, with one difference for `cflts` and `cfltu`:
//! they saturate whenever the exponent field plus the scale reaches 158
//! (159 for `cfltu`), before a zero exponent is read as zero, so a zero
//! saturates at scales of 158 and above. The model guards the corner
//! where that sum passes 413 (414 for `cfltu`), whose results the probe
//! does not determine (see `sail/fp.sail`).
//!
//! The estimates (pages 215 to 219): the ISA gives their format and
//! accuracy, not their values. `frest` and `frsqest` are table lookups on
//! the top five fraction bits (and, for `frsqest`, the exponent's parity),
//! and `fi` interpolates and truncates; the tables, the exponent rules and
//! the truncation are measured on a PS3 (Rebug 4.81.2 REX, the probe in
//! `tests/probe`): every one of the console's 65,568 estimate slots and
//! 16,384 interpolations is reproduced (`tests/console.rs`).
//!
//! Double precision ([`FDBL`], section 9.2): IEEE 754 in the slot's
//! rounding mode, with the choices the ISA leaves to the implementation
//! (page 198) as the console makes them: a denormal operand is read as a
//! zero of its sign and sets DENORM; every NaN result is the default QNaN
//! and an input NaN sets NAN; results may be denormal.

/// The intrinsic: `spu.pure_fext(op: u8, a: u32, b: u32, c: u32, i8: u8)
/// -> u36`, `i8` being a conversion's I8 field (0 for the others). The
/// low 32 bits are the result; bits 32, 33 and 34 are DIFF, UNF and OVF
/// (their order in an FPSCR word), bit 35 DBZ.
pub const FEXT: &str = "spu.pure_fext";

/// `a + b`.
pub const FA: u8 = 0;
/// `a - b`.
pub const FS: u8 = 1;
/// `a * b`.
pub const FM: u8 = 2;
/// `a * b + c`.
pub const FMA: u8 = 3;
/// `a * b - c`.
pub const FMS: u8 = 4;
/// `c - a * b`.
pub const FNMS: u8 = 5;
/// The signed integer `a` divided by `2^scale`, `scale = 155 - I8`.
pub const CSFLT: u8 = 6;
/// The unsigned integer `a` divided by `2^scale`, `scale = 155 - I8`.
pub const CUFLT: u8 = 7;
/// `a * 2^scale` as a signed integer, saturated, `scale = 173 - I8`.
pub const CFLTS: u8 = 8;
/// `a * 2^scale` as an unsigned integer, saturated, `scale = 173 - I8`.
pub const CFLTU: u8 = 9;
/// `frest a`.
pub const FREST: u8 = 10;
/// `frsqest a`.
pub const FRSQEST: u8 = 11;
/// `fi a, b`: the interpolation of the estimate `b` at `a`.
pub const FI: u8 = 12;

const DIFF: u128 = 1 << 32;
const UNF: u128 = 1 << 33;
const OVF: u128 = 1 << 34;
const DBZ: u128 = 1 << 35;

/// `frest`'s fractions by the operand's top five fraction bits, measured
/// on the console.
const FREST_T: [u32; 32] = [
    0x7FFBE0, 0x7F87A6, 0x70EF72, 0x708B40, 0x638B12, 0x633AEA, 0x5792C4, 0x574AA0, 0x4CCA7E,
    0x4C9262, 0x430A44, 0x42D62A, 0x3A2E12, 0x39FDFA, 0x3215E4, 0x31F1D2, 0x2AA9BE, 0x2A85AC,
    0x23D59A, 0x23BD8E, 0x1D8576, 0x1D8576, 0x17AD5A, 0x17AD5A, 0x124543, 0x124543, 0x0D392D,
    0x0D392D, 0x08851A, 0x08851A, 0x041D07, 0x041D07,
];

/// `frsqest`'s fractions by the exponent's parity (odd: the high half) and
/// the operand's top five fraction bits, measured on the console.
const FRSQEST_T: [u32; 64] = [
    0x350160, 0x34E954, 0x2F993D, 0x2F993D, 0x2AA523, 0x2AA523, 0x26190D, 0x26190D, 0x21E4F9,
    0x21E4F9, 0x1E00E9, 0x1E00E9, 0x1A5CD9, 0x1A5CD9, 0x16F8CB, 0x16F8CB, 0x13CCC0, 0x13CCC0,
    0x10CCB3, 0x10CCB3, 0x0E00AA, 0x0E00AA, 0x0B58A1, 0x0B58A1, 0x08D498, 0x08D498, 0x067491,
    0x067491, 0x043089, 0x043089, 0x020C83, 0x020C83, 0x7FFDF4, 0x7FD1DE, 0x7859C8, 0x783DBA,
    0x71559C, 0x71559C, 0x6AE57C, 0x6AE57C, 0x64F561, 0x64F561, 0x5F7149, 0x5F7149, 0x5A4D33,
    0x5A4D33, 0x55811F, 0x55811F, 0x51050F, 0x51050F, 0x4CC8FE, 0x4CC8FE, 0x48D0F0, 0x48D0F0,
    0x4510E4, 0x4510E4, 0x4180D7, 0x4180D7, 0x3E24CC, 0x3E24CC, 0x3AF4C3, 0x3AF4C3, 0x37E8BA,
    0x37E8BA,
];

/// `frest x`: the sign kept, the exponent `253 - e` (at least 0; 255 for a
/// zero exponent, which sets DBZ).
fn frest(x: u32) -> u128 {
    let e = (x >> 23) & 0xFF;
    let f = FREST_T[((x >> 18) & 31) as usize];
    let ee = if e == 0 {
        255
    } else {
        253u32.saturating_sub(e)
    };
    let dbz = if e == 0 { DBZ } else { 0 };
    u128::from((x & 0x8000_0000) | ee << 23 | f) | dbz
}

/// `frsqest x`: the sign cleared, the exponent `190 - (e + 1) / 2` (255 for
/// a zero exponent, which sets DBZ).
fn frsqest(x: u32) -> u128 {
    let e = (x >> 23) & 0xFF;
    let f = FRSQEST_T[((e & 1) << 5 | ((x >> 18) & 31)) as usize];
    let ee = if e == 0 { 255 } else { 190 - e.div_ceil(2) };
    let dbz = if e == 0 { DBZ } else { 0 };
    u128::from(ee << 23 | f) | dbz
}

/// `fi a, b` (page 219): `(-1)^S * (1.Base - 0.000Step * Y) * 2^(E - 127)`
/// with `Y = 0.a[13:31]`, truncated. Measured at the low exponents (probe
/// 2): an estimate with a zero exponent is zero, so the result is +0 with
/// no flag but DIFF for an odd input; a result whose exponent drops to 0
/// (a borrow at E = 1) underflows to +0 with UNF and DIFF.
fn fi(a: u32, b: u32) -> u128 {
    let e = (b >> 23) & 0xFF;
    let odd_in = if odd(a) || odd(b) { DIFF } else { 0 };
    if e == 0 {
        return odd_in;
    }
    let base = u64::from((b >> 10) & 0x1FFF);
    let step = u64::from(b & 0x3FF);
    let y = u64::from(a & 0x7_FFFF);
    // In units of 2^-32: 1.Base has 13 fraction bits, the step's binary
    // point is three places further left and Y has 19 bits.
    let m = ((8192 + base) << 19) - step * y;
    let p = 63 - m.leading_zeros(); // 32, or 31 after a borrow
    let f = (m >> (p - 23)) as u32;
    let ee = e - (32 - p);
    if ee == 0 {
        return UNF | DIFF;
    }
    let r = (b & 0x8000_0000) | ee << 23 | (f & 0x7F_FFFF);
    let d = if ee == 255 { DIFF } else { odd_in };
    u128::from(r) | d
}

/// An exact value: `(-1)^neg * mag * 2^exp`.
#[derive(Clone, Copy, Debug)]
struct Exact {
    neg: bool,
    mag: u128,
    exp: i32,
}

impl Exact {
    const ZERO: Exact = Exact {
        neg: false,
        mag: 0,
        exp: 0,
    };

    /// The extended-range value of `x`; a zero exponent is zero.
    fn of(x: u32) -> Exact {
        let e = (x >> 23) & 0xFF;
        if e == 0 {
            return Exact::ZERO;
        }
        Exact {
            neg: x >> 31 == 1,
            mag: u128::from((x & 0x7F_FFFF) | 0x80_0000),
            exp: e as i32 - 150,
        }
    }

    fn neg(self) -> Exact {
        Exact {
            neg: !self.neg,
            ..self
        }
    }

    /// The position one past the top set bit, in value terms.
    fn top(self) -> i32 {
        (128 - self.mag.leading_zeros()) as i32 + self.exp
    }
}

fn mul(x: Exact, y: Exact) -> Exact {
    if x.mag == 0 || y.mag == 0 {
        return Exact::ZERO;
    }
    Exact {
        neg: x.neg != y.neg,
        mag: x.mag * y.mag,
        exp: x.exp + y.exp,
    }
}

/// `x + y`, exact to far below the 24 bits a result keeps: the smaller
/// operand is aligned to the larger's top with a sticky bit, which can
/// only move the truncated result when it is the whole difference.
fn add(x: Exact, y: Exact) -> Exact {
    if x.mag == 0 {
        return y;
    }
    if y.mag == 0 {
        return x;
    }
    let base = x.top().max(y.top()) - 124;
    let align = |v: Exact| -> u128 {
        if v.exp >= base {
            v.mag << (v.exp - base)
        } else {
            let s = (base - v.exp) as u32;
            let kept = v.mag.checked_shr(s).unwrap_or(0);
            let lost = s >= 128 || kept << s != v.mag;
            kept | u128::from(lost)
        }
    };
    let (a, b) = (align(x), align(y));
    let (neg, mag) = if x.neg == y.neg {
        (x.neg, a + b)
    } else if a >= b {
        (x.neg, a - b)
    } else {
        (y.neg, b - a)
    };
    Exact {
        neg,
        mag,
        exp: base,
    }
}

/// Whether an operand makes the result possibly differ from IEEE's.
fn odd(x: u32) -> bool {
    let e = (x >> 23) & 0xFF;
    e == 0xFF || (e == 0 && x & 0x7F_FFFF != 0)
}

/// `v` truncated to an extended-range single, with its flags.
fn round(v: Exact) -> u128 {
    if v.mag == 0 {
        return 0;
    }
    let p = 127 - v.mag.leading_zeros() as i32;
    let biased = p + v.exp + 127;
    let sign = u128::from(v.neg) << 31;
    if biased > 255 {
        return OVF | DIFF | sign | 0x7FFF_FFFF;
    }
    if biased < 1 {
        return UNF | DIFF;
    }
    let m = if p >= 23 {
        v.mag >> (p - 23)
    } else {
        v.mag << (23 - p)
    };
    let r = sign | (biased as u128) << 23 | (m & 0x7F_FFFF);
    if biased == 255 {
        // Above Smax before truncation (page 195): the kept bits are all
        // ones and some lost bit is set.
        let lost = p > 23 && v.mag & ((1u128 << (p - 23)) - 1) != 0;
        if m & 0xFF_FFFF == 0xFF_FFFF && lost {
            return r | OVF | DIFF;
        }
        r | DIFF
    } else {
        r
    }
}

/// `v` truncated toward zero to an integer, as a magnitude capped at
/// `2^40` (beyond any 32-bit result).
fn to_int(v: Exact) -> u128 {
    if v.mag == 0 {
        return 0;
    }
    if v.exp >= 0 {
        if v.top() > 40 {
            1 << 40
        } else {
            v.mag << v.exp
        }
    } else {
        v.mag.checked_shr((-v.exp) as u32).unwrap_or(0)
    }
}

/// The result and flags of `op` (see [`FEXT`]).
pub fn eval(op: u8, a: u32, b: u32, c: u32, i8: u8) -> u128 {
    let (x, y, z) = (Exact::of(a), Exact::of(b), Exact::of(c));
    let in2 = if odd(a) || odd(b) { DIFF } else { 0 };
    let in3 = if odd(a) || odd(b) || odd(c) { DIFF } else { 0 };
    let bias = if op == CSFLT || op == CUFLT { 155 } else { 173 };
    let scale = bias - i32::from(i8);
    // The exponent field plus the scale: at or past 158 (cflts) or 159
    // (cfltu) the result saturates, a zero exponent included.
    let sum = ((a >> 23) & 0xFF) as i32 + scale;
    match op {
        FA => round(add(x, y)) | in2,
        FS => round(add(x, y.neg())) | in2,
        FM => round(mul(x, y)) | in2,
        FMA => round(add(mul(x, y), z)) | in3,
        FMS => round(add(mul(x, y), z.neg())) | in3,
        FNMS => round(add(z, mul(x, y).neg())) | in3,
        CSFLT | CUFLT => {
            let (neg, mag) = if op == CSFLT {
                let s = a as i32;
                (s < 0, u128::from(s.unsigned_abs()))
            } else {
                (false, u128::from(a))
            };
            round(Exact {
                neg,
                mag,
                exp: -scale,
            })
        }
        CFLTS if sum >= 158 => {
            if a >> 31 == 1 {
                0x8000_0000
            } else {
                0x7FFF_FFFF
            }
        }
        CFLTS => {
            let v = to_int(Exact {
                exp: x.exp + scale,
                ..x
            });
            if x.neg {
                if v >= 1 << 31 {
                    0x8000_0000
                } else {
                    (v as u32).wrapping_neg().into()
                }
            } else {
                v.min(0x7FFF_FFFF)
            }
        }
        FREST => frest(a),
        FRSQEST => frsqest(a),
        FI => fi(a, b),
        CFLTU => {
            if a >> 31 == 1 {
                0
            } else if sum >= 159 {
                0xFFFF_FFFF
            } else {
                to_int(Exact {
                    exp: x.exp + scale,
                    ..x
                })
                .min(0xFFFF_FFFF)
            }
        }
        _ => 0,
    }
}
// Double precision.

/// The intrinsic: `spu.pure_fdbl(op: u8, a: u64, b: u64, c: u64, rn: u8) ->
/// u70`. The low 64 bits are the result doubleword; bits 64 to 69 are the
/// slot's FPSCR flags DENORM, NAN, INV, INX, UNF and OVF (bit 69 OVF, as
/// they stand in an FPSCR word, page 200).
pub const FDBL: &str = "spu.pure_fdbl";

/// `a + b`.
pub const DFA: u8 = 0;
/// `a - b`.
pub const DFS: u8 = 1;
/// `a * b`.
pub const DFM: u8 = 2;
/// `a * b + c`.
pub const DFMA: u8 = 3;
/// `a * b - c`.
pub const DFMS: u8 = 4;
/// `-(a * b - c)`, a NaN not negated.
pub const DFNMS: u8 = 5;
/// `-(a * b + c)`, a NaN not negated.
pub const DFNMA: u8 = 6;
/// `a` rounded to single, in the doubleword's high word.
pub const FRDS: u8 = 7;
/// The single in `a`'s high word extended to double.
pub const FESD: u8 = 8;

const D_DENORM: u128 = 1 << 64;
const D_NAN: u128 = 1 << 65;
const D_INV: u128 = 1 << 66;
const D_INX: u128 = 1 << 67;
const D_UNF: u128 = 1 << 68;
const D_OVF: u128 = 1 << 69;

/// The default QNaN (page 197).
const QNAN: u64 = 0x7FF8_0000_0000_0000;

/// A double operand as the SPU reads it.
#[derive(Clone, Copy, Debug, PartialEq)]
enum Dv {
    Num(Exact),
    Inf(bool),
    Nan { signaling: bool },
}

/// `x` as an operand; a denormal is a zero of its sign and sets `den`.
fn dread(x: u64, den: &mut bool) -> Dv {
    let neg = x >> 63 == 1;
    let e = ((x >> 52) & 0x7FF) as i32;
    let f = x & ((1 << 52) - 1);
    match e {
        0x7FF if f == 0 => Dv::Inf(neg),
        0x7FF => Dv::Nan {
            signaling: f >> 51 == 0,
        },
        0 => {
            *den |= f != 0;
            Dv::Num(Exact {
                neg,
                mag: 0,
                exp: 0,
            })
        }
        _ => Dv::Num(Exact {
            neg,
            mag: u128::from(f | 1 << 52),
            exp: e - 1075,
        }),
    }
}

impl PartialEq for Exact {
    fn eq(&self, o: &Exact) -> bool {
        self.neg == o.neg && self.mag == o.mag && self.exp == o.exp
    }
}

/// The IEEE format a result is rounded to.
struct Fmt {
    /// Significand bits, the hidden one included.
    prec: i32,
    /// The smallest normal exponent.
    emin: i32,
    /// The exponent field's all-ones value.
    emax_field: u64,
    /// The fraction bits.
    frac: u32,
}

const DOUBLE: Fmt = Fmt {
    prec: 53,
    emin: -1022,
    emax_field: 0x7FF,
    frac: 52,
};

const SINGLE: Fmt = Fmt {
    prec: 24,
    emin: -126,
    emax_field: 0xFF,
    frac: 23,
};

/// `v` (nonzero) rounded to `fm` in mode `rn` (0 nearest even, 1 toward
/// zero, 2 toward +infinity, 3 toward -infinity): the bits (sign at bit
/// `frac + exponent bits`) and the flags INX, UNF (tiny before rounding and
/// inexact) and OVF.
fn dround(v: Exact, rn: u8, fm: &Fmt) -> (u64, u128) {
    let ebits = 64 - fm.emax_field.leading_zeros();
    let sign = u64::from(v.neg) << (fm.frac + ebits);
    let p = 127 - v.mag.leading_zeros() as i32;
    let top = p + v.exp;
    let mut q = top.max(fm.emin) - (fm.prec - 1);
    let shift = q - v.exp;
    let (mut m, rem_up, inexact) = if shift <= 0 {
        (v.mag << (-shift) as u32, false, false)
    } else {
        let s = shift as u32;
        let m = v.mag.checked_shr(s).unwrap_or(0);
        let rem = if s >= 128 {
            v.mag
        } else {
            v.mag & ((1u128 << s) - 1)
        };
        let half_cmp = if s > 128 {
            core::cmp::Ordering::Less
        } else {
            rem.cmp(&(1u128 << (s - 1)))
        };
        let up = match rn {
            0 => {
                half_cmp == core::cmp::Ordering::Greater
                    || (half_cmp == core::cmp::Ordering::Equal && m & 1 == 1)
            }
            1 => false,
            2 => !v.neg,
            _ => v.neg,
        } && rem != 0;
        (m, up, rem != 0)
    };
    if rem_up {
        m += 1;
    }
    if m >> fm.prec != 0 {
        m >>= 1;
        q += 1;
    }
    let mut flags = 0;
    if inexact {
        flags |= D_INX;
        if top < fm.emin {
            flags |= D_UNF;
        }
    }
    if m == 0 {
        return (sign, flags);
    }
    let field = if m >> (fm.prec - 1) != 0 {
        (q + (fm.prec - 1) + (fm.emax_field as i32 >> 1)) as u64
    } else {
        0
    };
    if field >= fm.emax_field {
        let big = match rn {
            0 => true,
            1 => false,
            2 => !v.neg,
            _ => v.neg,
        };
        let r = if big {
            fm.emax_field << fm.frac
        } else {
            (fm.emax_field - 1) << fm.frac | ((1 << fm.frac) - 1)
        };
        return (sign | r, D_OVF | D_INX);
    }
    let frac = (m as u64) & ((1 << fm.frac) - 1);
    (sign | field << fm.frac | frac, flags)
}

/// The rounded result of the exact `v`, or the signed zero `zneg` when `v`
/// is zero.
fn dresult(v: Exact, zneg: bool, rn: u8) -> u128 {
    if v.mag == 0 {
        return u128::from(u64::from(zneg) << 63);
    }
    let (r, f) = dround(v, rn, &DOUBLE);
    u128::from(r) | f
}

fn inf(neg: bool) -> u128 {
    u128::from(u64::from(neg) << 63 | 0x7FF << 52)
}

/// `a + b` on operands as read.
fn dadd(a: Dv, b: Dv, rn: u8) -> u128 {
    match (a, b) {
        (Dv::Inf(x), Dv::Inf(y)) if x != y => u128::from(QNAN) | D_INV,
        (Dv::Inf(x), _) | (_, Dv::Inf(x)) => inf(x),
        (Dv::Num(x), Dv::Num(y)) => {
            let zneg = if rn == 3 {
                x.neg || y.neg
            } else {
                x.neg && y.neg
            };
            dresult(add(x, y), zneg, rn)
        }
        _ => unreachable!("NaNs are taken first"),
    }
}

/// `a * b + c` (or `a * b` when `c` is `None`) on operands as read.
fn dmuladd(a: Dv, b: Dv, c: Option<Dv>, rn: u8) -> u128 {
    let zero = |v: Dv| matches!(v, Dv::Num(Exact { mag: 0, .. }));
    let sign = |v: Dv| match v {
        Dv::Num(x) => x.neg,
        Dv::Inf(n) => n,
        Dv::Nan { .. } => false,
    };
    let pneg = sign(a) ^ sign(b);
    let pinf = matches!(a, Dv::Inf(_)) || matches!(b, Dv::Inf(_));
    if pinf && (zero(a) || zero(b)) {
        return u128::from(QNAN) | D_INV;
    }
    if pinf {
        if let Some(Dv::Inf(cn)) = c
            && cn != pneg
        {
            return u128::from(QNAN) | D_INV;
        }
        return inf(pneg);
    }
    let (Dv::Num(x), Dv::Num(y)) = (a, b) else {
        unreachable!("NaNs are taken first")
    };
    let p = mul(x, y);
    let p = Exact { neg: pneg, ..p };
    match c {
        None => dresult(p, pneg, rn),
        Some(Dv::Inf(cn)) => inf(cn),
        Some(Dv::Num(z)) => {
            let zneg = if p.mag == 0 && z.mag == 0 {
                if rn == 3 {
                    pneg || z.neg
                } else {
                    pneg && z.neg
                }
            } else {
                rn == 3
            };
            dresult(add(p, z), zneg, rn)
        }
        Some(Dv::Nan { .. }) => unreachable!("NaNs are taken first"),
    }
}

/// The result and flags of the double-precision `op` (see [`FDBL`]).
pub fn eval_double(op: u8, a: u64, b: u64, c: u64, rn: u8) -> u128 {
    let rn = rn & 3;
    let mut den = false;
    let negb = |x: u64| x ^ (1 << 63);
    if op == FESD {
        let x = (a >> 32) as u32;
        let e = (x >> 23) & 0xFF;
        let f = x & 0x7F_FFFF;
        let neg = u64::from(x >> 31) << 63;
        return match (e, f) {
            (0xFF, 0) => u128::from(neg | 0x7FF << 52),
            (0xFF, _) => {
                let inv = if f >> 22 == 0 { D_INV } else { 0 };
                u128::from(QNAN) | D_NAN | inv
            }
            (0, 0) => u128::from(neg),
            (0, _) => u128::from(neg) | D_DENORM,
            _ => u128::from(neg | u64::from(e + 896) << 52 | u64::from(f) << 29),
        };
    }
    if op == FRDS {
        let x = dread(a, &mut den);
        let dflag = if den { D_DENORM } else { 0 };
        let neg = u64::from(a >> 63 == 1) << 31;
        let r: (u64, u128) = match x {
            Dv::Nan { signaling } => (0x7FC0_0000, D_NAN | if signaling { D_INV } else { 0 }),
            Dv::Inf(_) => (neg | 0x7F80_0000, 0),
            Dv::Num(v) if v.mag == 0 => (neg, 0),
            Dv::Num(v) => dround(v, rn, &SINGLE),
        };
        return u128::from(r.0 << 32) | r.1 | dflag;
    }
    let (b, c) = match op {
        DFS => (negb(b), c),
        DFMS | DFNMS => (b, negb(c)),
        _ => (b, c),
    };
    let x = dread(a, &mut den);
    let y = dread(b, &mut den);
    let three = matches!(op, DFMA | DFMS | DFNMS | DFNMA);
    let z = dread(c, &mut den);
    let dflag = if den { D_DENORM } else { 0 };
    let ops: &[Dv] = if three { &[x, y, z] } else { &[x, y] };
    let nans: Vec<bool> = ops
        .iter()
        .filter_map(|v| match v {
            Dv::Nan { signaling } => Some(*signaling),
            _ => None,
        })
        .collect();
    if !nans.is_empty() {
        let inv = if nans.iter().any(|s| *s) { D_INV } else { 0 };
        return u128::from(QNAN) | D_NAN | inv | dflag;
    }
    let r = match op {
        DFA | DFS => dadd(x, y, rn),
        DFM => dmuladd(x, y, None, rn),
        _ => dmuladd(x, y, Some(z), rn),
    };
    let r = if matches!(op, DFNMS | DFNMA) && r as u64 != QNAN {
        r ^ (1 << 63)
    } else {
        r
    };
    r | dflag
}
