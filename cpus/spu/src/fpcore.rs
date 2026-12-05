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
//! saturate, and set no flags (table 9-2).

/// The intrinsic: `spu.fext(op: u8, a: u32, b: u32, c: u32, scale: u8) ->
/// u35`. The low 32 bits are the result; bits 32, 33 and 34 are DIFF, UNF
/// and OVF (their order in an FPSCR word).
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
/// The signed integer `a` divided by `2^scale`.
pub const CSFLT: u8 = 6;
/// The unsigned integer `a` divided by `2^scale`.
pub const CUFLT: u8 = 7;
/// `a * 2^scale` as a signed integer, saturated.
pub const CFLTS: u8 = 8;
/// `a * 2^scale` as an unsigned integer, saturated.
pub const CFLTU: u8 = 9;

const DIFF: u128 = 1 << 32;
const UNF: u128 = 1 << 33;
const OVF: u128 = 1 << 34;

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
pub fn eval(op: u8, a: u32, b: u32, c: u32, scale: u8) -> u128 {
    let (x, y, z) = (Exact::of(a), Exact::of(b), Exact::of(c));
    let in2 = if odd(a) || odd(b) { DIFF } else { 0 };
    let in3 = if odd(a) || odd(b) || odd(c) { DIFF } else { 0 };
    let scale = i32::from(scale);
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
        CFLTU => {
            if x.neg {
                0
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
