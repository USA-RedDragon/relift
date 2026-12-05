//! The IEEE arithmetic core the PowerPC floating-point templates call
//! through the pure intrinsic [`FCORE`]: one operation on finite operands
//! (zeros included), rounded once to double or single precision in one of
//! the four rounding modes, with the inexact (FI), fraction-rounded (FR),
//! overflow and underflow outcomes and, for conversions to integers, the
//! out-of-range outcome. Every PowerPC rule above IEEE arithmetic (NaNs,
//! infinities, invalid operations, FPSCR, the CPU's own values) is in the
//! Sail model, `cpus/ppc/sail/fp.sail`; this is the arithmetic the model
//! cuts, as `FPAdd` and the rest are cut on ARM. The runtime implements the
//! same contract in C with SoftFloat.
//!
//! Exactness: every operation forms the exact result as an integer
//! significand and an exponent, with a sticky bit for what lies below it
//! (a division's remainder, a square root's, bits shifted out far below
//! the rounding point), and rounds it once. Tininess is detected before
//! rounding, as PowerPC does.

/// The name of the intrinsic: `(op, a, b, c, ctl) -> result`.
///
/// `ctl` is the rounding mode (FPSCR RN, bits 1:0) and the single-precision
/// flag (bit 2). The result is the 64-bit value (a double, or a single
/// widened to double) in bits 63:0, then FI (64), FR (65), overflow (66),
/// underflow (67) and, for a conversion to an integer, out of range (68).
pub const FCORE: &str = "ppc.pure_fcore";

/// `a + b`.
pub const ADD: u8 = 0;
/// `a - b`.
pub const SUB: u8 = 1;
/// `a × c`.
pub const MUL: u8 = 2;
/// `a ÷ b`.
pub const DIV: u8 = 3;
/// `√b`.
pub const SQRT: u8 = 4;
/// `a × c + b`, rounded once.
pub const MADD: u8 = 5;
/// `a × c - b`, rounded once.
pub const MSUB: u8 = 6;
/// `b` rounded to the target precision (`frsp`).
pub const ROUND: u8 = 7;
/// `b` to a 32-bit signed integer in the rounding mode, saturated.
pub const TO_I32: u8 = 8;
/// `b` to a 64-bit signed integer in the rounding mode, saturated.
pub const TO_I64: u8 = 9;
/// The 64-bit signed integer `b` to floating point.
pub const FROM_I64: u8 = 10;

/// Inexact.
pub const FI: u128 = 1 << 64;
/// The result's magnitude is greater than the exact one's.
pub const FR: u128 = 1 << 65;
/// Overflow.
pub const OX: u128 = 1 << 66;
/// Underflow (tiny before rounding and inexact).
pub const UX: u128 = 1 << 67;
/// A conversion's operand is out of the integer's range.
pub const RANGE: u128 = 1 << 68;

/// A finite value: `(-1)^neg × sig × 2^exp`, plus `sticky` for a nonzero
/// part below `sig`'s last bit.
#[derive(Clone, Copy, Debug)]
struct Exact {
    neg: bool,
    sig: u128,
    exp: i32,
    sticky: bool,
}

fn bitlen(x: u128) -> i32 {
    128 - x.leading_zeros() as i32
}

/// A double's finite value; `None` for an infinity or a NaN.
fn unpack(x: u64) -> Option<Exact> {
    let neg = x >> 63 == 1;
    let e = ((x >> 52) & 0x7FF) as i32;
    let f = u128::from(x & ((1 << 52) - 1));
    match e {
        0x7FF => None,
        0 => Some(Exact {
            neg,
            sig: f,
            exp: -1074,
            sticky: false,
        }),
        _ => Some(Exact {
            neg,
            sig: f | (1 << 52),
            exp: e - 1075,
            sticky: false,
        }),
    }
}

/// `x` shifted right by `n` with the bits shifted out ORed into the last
/// bit (jammed); only for values whose rounding point lies far above.
fn jam(x: u128, n: i32) -> u128 {
    if n <= 0 {
        return x;
    }
    if n >= 128 {
        return u128::from(x != 0);
    }
    (x >> n) | u128::from(x & ((1u128 << n) - 1) != 0)
}

/// `a + b` exactly up to a jammed bit far below any rounding point, and
/// the sign of an exact zero (`+0`, or `-0` rounding toward minus
/// infinity, or when both are negative).
fn add(a: Exact, b: Exact, rn: u8) -> Exact {
    if a.sig == 0 && b.sig != 0 {
        return b;
    }
    if b.sig == 0 && a.sig != 0 {
        return a;
    }
    let top = (a.exp + bitlen(a.sig)).max(b.exp + bitlen(b.sig));
    let t = top - 124;
    let align = |x: Exact| -> u128 {
        if x.sig == 0 {
            0
        } else if x.exp >= t {
            x.sig << (x.exp - t)
        } else {
            jam(x.sig, t - x.exp)
        }
    };
    let (ma, mb) = (align(a), align(b));
    let (neg, sig) = if a.neg == b.neg {
        (a.neg, ma + mb)
    } else if ma >= mb {
        (a.neg, ma - mb)
    } else {
        (b.neg, mb - ma)
    };
    if sig == 0 {
        let neg = if a.neg == b.neg { a.neg } else { rn == 3 };
        return Exact {
            neg,
            sig: 0,
            exp: 0,
            sticky: false,
        };
    }
    Exact {
        neg,
        sig,
        exp: t,
        sticky: false,
    }
}

fn mul(a: Exact, c: Exact) -> Exact {
    Exact {
        neg: a.neg != c.neg,
        sig: a.sig * c.sig,
        exp: a.exp + c.exp,
        sticky: false,
    }
}

fn div(a: Exact, b: Exact) -> Exact {
    let neg = a.neg != b.neg;
    if a.sig == 0 || b.sig == 0 {
        return Exact {
            neg,
            sig: 0,
            exp: 0,
            sticky: false,
        };
    }
    let sh = 126 - bitlen(a.sig);
    let n = a.sig << sh;
    Exact {
        neg,
        sig: n / b.sig,
        exp: a.exp - sh - b.exp,
        sticky: !n.is_multiple_of(b.sig),
    }
}

fn isqrt(n: u128) -> u128 {
    if n == 0 {
        return 0;
    }
    let mut x = 1u128 << ((bitlen(n) + 1) / 2);
    loop {
        let y = (x + n / x) >> 1;
        if y >= x {
            break;
        }
        x = y;
    }
    while x * x > n {
        x -= 1;
    }
    while (x + 1) * (x + 1) <= n {
        x += 1;
    }
    x
}

fn sqrt(b: Exact) -> Exact {
    if b.sig == 0 {
        return b;
    }
    let mut sh = 120 - bitlen(b.sig);
    if (b.exp - sh) % 2 != 0 {
        sh += 1;
    }
    let n = b.sig << sh;
    let r = isqrt(n);
    Exact {
        neg: b.neg,
        sig: r,
        exp: (b.exp - sh) / 2,
        sticky: r * r != n,
    }
}

/// The precision, the least normal exponent and the greatest exponent of
/// double (`false`) or single (`true`).
fn format(single: bool) -> (i32, i32, i32) {
    if single {
        (24, -126, 127)
    } else {
        (53, -1022, 1023)
    }
}

/// Rounds `x` (nonzero, or zero with its sign) to the format; gives the
/// double bits and the outcome flags.
fn round(x: Exact, rn: u8, single: bool) -> u128 {
    let (p, emin, emax) = format(single);
    let sign = u128::from(x.neg) << 63;
    if x.sig == 0 && !x.sticky {
        return sign;
    }
    let big = x.sig.max(1);
    let top = x.exp + bitlen(big) - 1;
    let tiny = top < emin;
    let q = (top - (p - 1)).max(emin - (p - 1));
    let shift = q - x.exp;
    let (mut keep, half, rest) = if shift <= 0 {
        (x.sig << (-shift), false, x.sticky)
    } else if shift > 128 {
        (0, false, x.sig != 0 || x.sticky)
    } else {
        let keep = if shift == 128 { 0 } else { x.sig >> shift };
        let half = (x.sig >> (shift - 1)) & 1 == 1;
        let below = if shift == 1 {
            0
        } else {
            x.sig & ((1u128 << (shift - 1)) - 1)
        };
        (keep, half, below != 0 || x.sticky)
    };
    let inexact = half || rest;
    let up = match rn {
        0 => half && (rest || keep & 1 == 1),
        1 => false,
        2 => inexact && !x.neg,
        _ => inexact && x.neg,
    };
    let mut q = q;
    if up {
        keep += 1;
        if keep == 1u128 << p {
            keep >>= 1;
            q += 1;
        }
    }
    let mut flags = 0;
    if inexact {
        flags |= FI;
    }
    if up {
        flags |= FR;
    }
    if tiny && inexact {
        flags |= UX;
    }
    if keep != 0 && q + bitlen(keep) - 1 > emax {
        let to_inf = match rn {
            0 => true,
            1 => false,
            2 => !x.neg,
            _ => x.neg,
        };
        let mag = if to_inf {
            0x7FF0_0000_0000_0000u128
        } else if single {
            0x47EF_FFFF_E000_0000
        } else {
            0x7FEF_FFFF_FFFF_FFFF
        };
        let fr = if to_inf { FR } else { 0 };
        return sign | mag | FI | OX | fr;
    }
    let normal = keep >= 1u128 << (p - 1);
    let (e, frac) = if normal {
        (q + (p - 1), keep & ((1u128 << (p - 1)) - 1))
    } else {
        (emin - 1, keep)
    };
    let bits = if single {
        widen(x.neg, e, frac as u64)
    } else {
        let be = if normal { (e + 1023) as u128 } else { 0 };
        sign | (be << 52) | frac
    };
    bits | flags
}

/// The double bits of the single `(-1)^neg × 1.frac × 2^e` (or the
/// subnormal `0.frac × 2^(e+1)` when `e` is -127).
fn widen(neg: bool, e: i32, frac: u64) -> u128 {
    let sign = u128::from(neg) << 63;
    if e == -127 {
        if frac == 0 {
            return sign;
        }
        let lead = 63 - frac.leading_zeros() as i32;
        let exp = -149 + lead;
        let f = (u128::from(frac) << (52 - lead)) & ((1u128 << 52) - 1);
        return sign | (((exp + 1023) as u128) << 52) | f;
    }
    sign | (((e + 1023) as u128) << 52) | (u128::from(frac) << 29)
}

/// `b` to an integer of `bits` bits in the rounding mode.
fn to_int(b: u64, rn: u8, bits: u32) -> u128 {
    let max = (1u128 << (bits - 1)) - 1;
    let x = match unpack(b) {
        Some(x) => x,
        None if b & 0x000F_FFFF_FFFF_FFFF == 0 => {
            let neg = b >> 63 == 1;
            let sat = if neg { 1u128 << (bits - 1) } else { max };
            let sat = if neg && bits == 32 {
                sat | 0xFFFF_FFFF_0000_0000
            } else {
                sat
            };
            return sat | RANGE;
        }
        None => return RANGE,
    };
    let (mag, inexact, up) = if x.exp >= 0 {
        if x.sig != 0 && bitlen(x.sig) + x.exp > bits as i32 {
            (u128::MAX, false, false)
        } else {
            (x.sig << x.exp, false, false)
        }
    } else {
        let s = -x.exp;
        let keep = if s >= 128 { 0 } else { x.sig >> s };
        let half = s <= 128 && (x.sig >> (s - 1)) & 1 == 1;
        let rest = s > 1 && x.sig & ((1u128 << (s - 1).min(127)) - 1) != 0;
        let inexact = half || rest;
        let up = match rn {
            0 => half && (rest || keep & 1 == 1),
            1 => false,
            2 => inexact && !x.neg,
            _ => inexact && x.neg,
        };
        (keep + u128::from(up), inexact, up)
    };
    let limit = if x.neg { max + 1 } else { max };
    if mag > limit {
        let sat = if x.neg { 1u128 << (bits - 1) } else { max };
        let sat = if x.neg && bits == 32 {
            sat | 0xFFFF_FFFF_0000_0000
        } else {
            sat
        };
        return sat | RANGE;
    }
    let mask = if bits == 64 {
        u128::from(u64::MAX)
    } else {
        (1u128 << bits) - 1
    };
    let v = if x.neg {
        (0u128.wrapping_sub(mag)) & mask
    } else {
        mag
    };
    let v = if bits == 32 && v >> 31 & 1 == 1 {
        v | 0xFFFF_FFFF_0000_0000
    } else {
        v
    };
    let mut flags = 0;
    if inexact {
        flags |= FI;
    }
    if up {
        flags |= FR;
    }
    v | flags
}

fn from_i64(b: u64, rn: u8, single: bool) -> u128 {
    let neg = (b as i64) < 0;
    let mag = if neg { (b as i64).unsigned_abs() } else { b };
    round(
        Exact {
            neg,
            sig: u128::from(mag),
            exp: 0,
            sticky: false,
        },
        rn,
        single,
    )
}

/// Runs operation `op` on `a`, `b` and `c` (double bits) under `ctl`. An
/// operand that is an infinity or a NaN gives 0: the model never uses such
/// a result.
pub fn eval(op: u8, a: u64, b: u64, c: u64, ctl: u8) -> u128 {
    let op = op & 0xF;
    let rn = ctl & 3;
    let single = ctl & 4 != 0;
    match op {
        TO_I32 => return to_int(b, rn, 32),
        TO_I64 => return to_int(b, rn, 64),
        FROM_I64 => return from_i64(b, rn, single),
        _ => {}
    }
    let (Some(xa), Some(xb), Some(xc)) = (unpack(a), unpack(b), unpack(c)) else {
        return 0;
    };
    let neg = |x: Exact| Exact { neg: !x.neg, ..x };
    let x = match op {
        ADD => add(xa, xb, rn),
        SUB => add(xa, neg(xb), rn),
        MUL => mul(xa, xc),
        DIV => {
            if xb.sig == 0 {
                return 0;
            }
            div(xa, xb)
        }
        SQRT => {
            if xb.neg && xb.sig != 0 {
                return 0;
            }
            sqrt(xb)
        }
        MADD => add(mul(xa, xc), xb, rn),
        MSUB => add(mul(xa, xc), neg(xb), rn),
        ROUND => xb,
        _ => return 0,
    };
    round(x, rn, single)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn f(x: f64) -> u64 {
        x.to_bits()
    }

    fn val(r: u128) -> f64 {
        f64::from_bits(r as u64)
    }

    /// A deterministic stream of doubles covering every exponent band,
    /// subnormals, zeros and near-overflow values.
    fn operands(n: usize) -> Vec<f64> {
        let mut s = 0x9E37_79B9_7F4A_7C15u64;
        let mut out = vec![
            0.0,
            -0.0,
            1.0,
            -1.0,
            f64::MIN_POSITIVE,
            5e-324,
            f64::MAX,
            -f64::MAX,
        ];
        while out.len() < n {
            s ^= s << 13;
            s ^= s >> 7;
            s ^= s << 17;
            let x = f64::from_bits(s);
            if x.is_finite() {
                out.push(x);
            }
            let y = f64::from_bits((s & 0x800F_FFFF_FFFF_FFFF) | ((s >> 20) % 160 + 950) << 52);
            out.push(y);
        }
        out
    }

    #[test]
    fn round_to_nearest_matches_the_host() {
        let xs = operands(600);
        for (i, &a) in xs.iter().enumerate() {
            for &b in xs.iter().skip(i % 7).step_by(7) {
                let c = xs[(i * 31) % xs.len()];
                let cases = [
                    (ADD, a + b),
                    (SUB, a - b),
                    (MUL, a * c),
                    (MADD, a.mul_add(c, b)),
                    (MSUB, a.mul_add(c, -b)),
                ];
                for (op, want) in cases {
                    let got = eval(op, f(a), f(b), f(c), 0);
                    assert_eq!(
                        val(got).to_bits(),
                        want.to_bits(),
                        "op {op} {a:e} {b:e} {c:e}"
                    );
                }
                if b != 0.0 {
                    assert_eq!(
                        val(eval(DIV, f(a), f(b), 0, 0)).to_bits(),
                        (a / b).to_bits(),
                        "{a:e} / {b:e}"
                    );
                }
                let (a32, c32) = (f64::from(a as f32), f64::from(c as f32));
                if a32.is_finite() && c32.is_finite() {
                    let want = (a32 * c32) as f32;
                    let got = eval(MUL, f(a32), 0, f(c32), 4);
                    if want.is_finite() {
                        assert_eq!(val(got), f64::from(want), "single {a32:e} * {c32:e}");
                    }
                }
            }
            if a >= 0.0 {
                assert_eq!(
                    val(eval(SQRT, 0, f(a), 0, 0)).to_bits(),
                    a.sqrt().to_bits(),
                    "sqrt {a:e}"
                );
            }
            let r = eval(ROUND, 0, f(a), 0, 4);
            let want = a as f32;
            if want.is_finite() {
                assert_eq!(val(r), f64::from(want), "frsp {a:e}");
            } else {
                assert!(r & OX != 0, "frsp overflow {a:e}");
            }
        }
    }

    #[test]
    fn inexact_and_fraction_rounded_follow_the_exact_result() {
        let r = eval(ADD, f(1.0), f(1e-30), 0, 0);
        assert_eq!(val(r), 1.0);
        assert!(r & FI != 0 && r & FR == 0);
        let r = eval(ADD, f(1.0), f(1e-30), 0, 2);
        assert_eq!(val(r), 1.0 + f64::EPSILON);
        assert!(r & FI != 0 && r & FR != 0);
        let r = eval(ADD, f(1.0), f(1.0), 0, 0);
        assert_eq!(r, u128::from(f(2.0)));
        let r = eval(
            MADD,
            0,
            (-f64::from_bits(0x000F_FFFF_FFFF_FFFF)).to_bits(),
            f(f64::MAX),
            0,
        );
        assert_eq!(
            r,
            u128::from(0x800F_FFFF_FFFF_FFFFu64),
            "a zero product keeps the addend"
        );
        let r = eval(SUB, f(1.0), f(1.0), 0, 3);
        assert_eq!(r, u128::from(f(-0.0)));
        let r = eval(MUL, f(f64::MAX), 0, f(2.0), 1);
        assert_eq!(r & 0xFFFF_FFFF_FFFF_FFFF, u128::from(f(f64::MAX)));
        assert!(r & OX != 0 && r & FR == 0);
        let r = eval(MUL, f(f64::MIN_POSITIVE), 0, f(0.75), 0);
        assert!(r & UX == 0, "tiny but exact");
        let r = eval(MUL, f(5e-324), 0, f(0.75), 0);
        assert!(r & UX != 0 && r & FI != 0, "tiny and inexact");
    }

    #[test]
    fn conversions_saturate_and_round_by_mode() {
        assert_eq!(eval(TO_I32, 0, f(-1.0), 0, 1) as u64, 0xFFFF_FFFF_FFFF_FFFF);
        assert_eq!(eval(TO_I32, 0, f(2.5), 0, 0) as u64, 2);
        assert_eq!(eval(TO_I32, 0, f(2.5), 0, 2) as u64, 3);
        assert_eq!(eval(TO_I32, 0, f(-2.5), 0, 3) as u64, 0xFFFF_FFFF_FFFF_FFFD);
        let r = eval(TO_I32, 0, f(3e9), 0, 1);
        assert_eq!((r as u64, r & RANGE != 0), (0x7FFF_FFFF, true));
        let r = eval(TO_I32, 0, f(-2147483648.0), 0, 1);
        assert_eq!((r as u64, r & RANGE != 0), (0xFFFF_FFFF_8000_0000, false));
        let r = eval(TO_I64, 0, f(-1e300), 0, 1);
        assert_eq!((r as u64, r & RANGE != 0), (0x8000_0000_0000_0000, true));
        assert_eq!(val(eval(FROM_I64, 0, (-3i64) as u64, 0, 0)), -3.0);
        let r = eval(FROM_I64, 0, u64::MAX >> 1, 0, 0);
        assert_eq!(val(r), 9_223_372_036_854_775_808.0);
        assert!(r & FI != 0);
    }
}
