//! The IEEE arithmetic core the PowerPC floating-point templates call
//! through the pure intrinsic [`FCORE`]: one operation on finite operands
//! (zeros included), rounded once to double or single precision in one of
//! the four rounding modes, with the inexact (FI), fraction-rounded (FR),
//! overflow and underflow outcomes and, for conversions to integers, the
//! out-of-range outcome. Every PowerPC rule above IEEE arithmetic (NaNs,
//! infinities, invalid operations, FPSCR, the CPU's own values) is in the
//! Sail model, `cpus/ppc/sail/fp.sail`; this is the arithmetic the model
//! cuts, as `FPAdd` and the rest are cut on ARM. The runtime implements the
//! same numeric contract in C.
//!
//! Exactness: every operation forms the exact result as an integer
//! significand and an exponent, with a sticky bit for what lies below it
//! (a division's remainder, a square root's, bits shifted out far below
//! the rounding point), and rounds it once. Tininess is detected before
//! rounding, as PowerPC does.

#[path = "estimate.rs"]
mod estimate;

/// The name of the intrinsic: `(op, a, b, c, ctl) -> result`.
///
/// `ctl` is the rounding mode (FPSCR RN, bits 1:0), the single-precision
/// flag (bit 2), FPSCR OE (bit 3), UE (bit 4) and NI (bit 5), and the
/// estimate tables of Xenon rather than the 750 (bit 6). The result is the
/// 64-bit value (a double, or a single widened to double) in bits 63:0,
/// then FI (64), FR (65), overflow (66), underflow (67) and, for a
/// conversion to an integer, out of range (68); for an estimate, bit 68
/// says the CPU's value for that operand is not known.
///
/// Enabled exceptions follow Power ISA 2.02 Book I 4.4: with OE an
/// overflowing result is rounded with an unbounded exponent and its
/// exponent lowered by 1536 (192 in single precision); with UE a result
/// tiny before rounding is scaled up by the same amount before it is
/// rounded, and UX is set even when it is exact. Non-IEEE mode (NI, the 750
/// only) flushes a result tiny before rounding to a zero of its sign and
/// keeps the operands, as Dolphin's hardware test `cputest/ni.cpp` shows;
/// UE takes precedence over NI.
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
/// The reciprocal estimate of `b` (`fres`), a finite nonzero operand.
pub const RES: u8 = 11;
/// The reciprocal square root estimate of `b` (`frsqrte`), a positive
/// finite nonzero operand.
pub const RSQRTE: u8 = 12;
/// A VMX estimate of the single in the low word of `b`: `a` 0 is `vrefp`,
/// 1 `vrsqrtefp`, 2 `vlogefp` and 3 `vexptefp`; NI in `ctl` is VSCR NJ.
/// The result is the single in the low word, every operand class
/// included.
pub const VEST: u8 = 13;
/// `b` rounded to an integral value in the rounding mode of `ctl` (`vrfin`,
/// `vrfiz`, `vrfip`, `vrfim`), a finite operand.
pub const RINT: u8 = 14;
/// A half conversion of VMX128's Direct3D formats: `a` 0 gives the half of
/// the single in the low word of `b`, rounded toward zero; `a` 1 the single
/// of the half in the low 16 bits of `b`. As x86 F16C does (Xenia's
/// conversion): an overflow toward zero gives the largest finite half, a
/// NaN keeps its sign and the top of its payload, made quiet.
pub const HALF: u8 = 15;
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
/// A conversion's operand is out of the integer's range, or an estimate's
/// value is not known for the CPU.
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

/// What rounding takes from `ctl`.
#[derive(Clone, Copy)]
struct Mode {
    rn: u8,
    single: bool,
    oe: bool,
    ue: bool,
    ni: bool,
}

impl Mode {
    fn of(ctl: u8) -> Mode {
        Mode {
            rn: ctl & 3,
            single: ctl & 4 != 0,
            oe: ctl & 8 != 0,
            ue: ctl & 16 != 0,
            ni: ctl & 32 != 0,
        }
    }
}

/// Rounds `x` (nonzero, or zero with its sign) to the format; gives the
/// double bits and the outcome flags.
fn round(x: Exact, m: Mode) -> u128 {
    let (p, emin, emax) = format(m.single);
    let adj = if m.single { 192 } else { 1536 };
    let sign = u128::from(x.neg) << 63;
    if x.sig == 0 && !x.sticky {
        return sign;
    }
    let top = x.exp + bitlen(x.sig.max(1)) - 1;
    if top < emin {
        if m.ue {
            let r = round_in(
                Exact {
                    exp: x.exp + adj,
                    ..x
                },
                m.rn,
                m.single,
                p,
                emin,
                emax,
                0,
            );
            return r | UX;
        }
        if m.ni {
            return sign | FI | UX;
        }
    }
    let oe = if m.oe { adj } else { 0 };
    round_in(x, m.rn, m.single, p, emin, emax, oe)
}

/// Rounds `x` to `p` bits with normal exponents `emin` to `emax`; an
/// overflow saturates by the rounding mode, or, with `oe` nonzero, keeps
/// the rounded value with its exponent lowered by `oe`.
fn round_in(x: Exact, rn: u8, single: bool, p: i32, emin: i32, emax: i32, oe: i32) -> u128 {
    let sign = u128::from(x.neg) << 63;
    let top = x.exp + bitlen(x.sig.max(1)) - 1;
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
        if oe != 0 {
            let e = q + p - 1 - oe;
            let frac = (keep & ((1u128 << (p - 1)) - 1)) as u64;
            let bits = if single {
                widen(x.neg, e, frac)
            } else {
                sign | (((e + 1023) as u128) << 52) | u128::from(frac)
            };
            return bits | flags | OX;
        }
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

/// `b` rounded to an integral double in rounding mode `rn` (0 nearest even,
/// 1 toward zero, 2 toward +infinity, 3 toward -infinity).
fn rint(b: u64, rn: u8) -> u64 {
    let x = f64::from_bits(b);
    let r = match rn {
        0 => x.round_ties_even(),
        1 => x.trunc(),
        2 => x.ceil(),
        _ => x.floor(),
    };
    r.to_bits()
}

/// The Cell PPE's `vlogefp` estimate per 1/16 of the significand, in
/// 2048ths with a step per 1/2048 (RPCS3's `ppu_vlogefp_segments`).
const VLOGEFP: [(u32, u32); 16] = [
    (0x0000, 12),
    (0x0600, 10),
    (0x0b00, 10),
    (0x1000, 9),
    (0x1480, 9),
    (0x1900, 9),
    (0x1d80, 8),
    (0x2180, 8),
    (0x2580, 8),
    (0x297f, 7),
    (0x2cff, 7),
    (0x307f, 7),
    (0x33fe, 6),
    (0x36fe, 6),
    (0x39fe, 6),
    (0x3cfe, 6),
];

/// The Cell PPE's `vexptefp` significand per 1/16 of the fraction of the
/// exponent (RPCS3's `ppu_vexptefp_segments`).
const VEXPTEFP: [(u32, u32); 16] = [
    (0x0006, 6),
    (0x0306, 6),
    (0x0606, 6),
    (0x0906, 6),
    (0x0c07, 7),
    (0x0f87, 7),
    (0x1307, 7),
    (0x1680, 8),
    (0x1a80, 8),
    (0x1e80, 8),
    (0x2288, 9),
    (0x2708, 9),
    (0x2b88, 9),
    (0x3008, 10),
    (0x3508, 10),
    (0x3a08, 12),
];

/// The half of the single `x`, rounded toward zero.
fn half_of(x: u32) -> u16 {
    let sign = ((x >> 16) & 0x8000) as u16;
    let exp = ((x >> 23) & 0xFF) as i32;
    let m = x & 0x7F_FFFF;
    if exp == 0xFF {
        return if m != 0 {
            sign | 0x7E00 | (m >> 13) as u16
        } else {
            sign | 0x7C00
        };
    }
    if exp == 0 {
        return sign;
    }
    let e = exp - 127;
    if e > 15 {
        return sign | 0x7BFF;
    }
    if e >= -14 {
        return sign | (((e + 15) as u16) << 10) | (m >> 13) as u16;
    }
    let shift = -e - 1;
    if shift >= 24 {
        return sign;
    }
    sign | ((0x80_0000 | m) >> shift) as u16
}

/// The single of the half `h`, exact.
fn single_of_half(h: u16) -> u32 {
    let sign = u32::from(h & 0x8000) << 16;
    let e = u32::from((h >> 10) & 0x1F);
    let m = u32::from(h & 0x3FF);
    if e == 0x1F {
        return if m != 0 {
            sign | 0x7FC0_0000 | (m << 13)
        } else {
            sign | 0x7F80_0000
        };
    }
    if e == 0 {
        if m == 0 {
            return sign;
        }
        let p = 31 - m.leading_zeros();
        let frac = (m << (23 - p)) & 0x7F_FFFF;
        return sign | ((p + 127 - 24) << 23) | frac;
    }
    sign | ((e + 112) << 23) | (m << 13)
}

/// The exponent and fraction of a single with a nonzero fraction and a
/// zero exponent field, normalized.
fn normalize(m: u32) -> (i32, u32) {
    let shift = m.leading_zeros() - 8;
    (1 - shift as i32, (m << shift) & 0x7F_FFFF)
}

/// The VMX estimate `kind` (see [`VEST`]) of the single `x` on the Cell
/// PPE, the design Xenon's core shares (not checked on a Xenon); `nj`
/// takes denormal operands and results as zeros.
fn vmx_log_or_exp(kind: u64, x: u32, nj: bool) -> u32 {
    const INF: u32 = 0x7F80_0000;
    const QNAN: u32 = 0x7FC0_0000;
    let sign = x & 0x8000_0000;
    let exp = ((x >> 23) & 0xFF) as i32;
    let frac = x & 0x7F_FFFF;
    let nan = exp == 0xFF && frac != 0;
    if nan {
        return x | 0x40_0000;
    }
    let zero = exp == 0 && (nj || frac == 0);
    let (e, m) = if exp == 0 && !zero {
        normalize(frac)
    } else {
        (exp, frac)
    };
    match kind {
        2 => {
            if exp == 0xFF {
                return if sign != 0 { QNAN } else { x };
            }
            if zero {
                return 0xFF80_0000;
            }
            if sign != 0 {
                return QNAN;
            }
            let key = m >> 12;
            let (base, step) = VLOGEFP[(key >> 7) as usize];
            let fixed = (e - 127) * 2048 + ((base + step * (key & 0x7F)) >> 3) as i32;
            (fixed as f32 / 2048.0).to_bits()
        }
        _ => {
            if exp == 0xFF {
                return if sign != 0 { 0 } else { x };
            }
            if exp > 150 {
                return if sign != 0 { 0 } else { INF };
            }
            let full = i64::from(frac | 0x80_0000);
            let mag = if exp >= 135 {
                full << (exp - 135)
            } else if exp > 111 {
                full >> (135 - exp)
            } else {
                0
            };
            let fixed = (if sign != 0 { -mag } else { mag }) >> 4;
            let r = 127 + (fixed >> 11);
            if r >= 0xFF {
                return INF;
            }
            if r <= 0 {
                return 0;
            }
            let (base, step) = VEXPTEFP[((fixed >> 7) & 0xF) as usize];
            (r as u32) << 23 | ((base + step * (fixed & 0x7F) as u32) >> 3) << 12
        }
    }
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

fn from_i64(b: u64, m: Mode) -> u128 {
    let neg = (b as i64) < 0;
    let mag = if neg { (b as i64).unsigned_abs() } else { b };
    round(
        Exact {
            neg,
            sig: u128::from(mag),
            exp: 0,
            sticky: false,
        },
        m,
    )
}

/// Runs operation `op` on `a`, `b` and `c` (double bits) under `ctl`. An
/// operand that is an infinity or a NaN gives 0: the model never uses such
/// a result.
pub fn eval(op: u8, a: u64, b: u64, c: u64, ctl: u8) -> u128 {
    let op = op & 0xF;
    let m = Mode::of(ctl);
    let xenon = ctl & 64 != 0;
    match op {
        TO_I32 => return to_int(b, m.rn, 32),
        TO_I64 => return to_int(b, m.rn, 64),
        FROM_I64 => return from_i64(b, m),
        VEST if a <= 1 => return u128::from(estimate::vector(a == 1, b as u32, m.ni)),
        VEST => return u128::from(vmx_log_or_exp(a, b as u32, m.ni)),
        HALF if a == 0 => return u128::from(half_of(b as u32)),
        HALF => return u128::from(single_of_half(b as u16)),
        RINT if (b >> 52) & 0x7FF == 0x7FF => return 0,
        RINT => return u128::from(rint(b, m.rn)),
        RES | RSQRTE => return estimate::scalar(op == RSQRTE, b, xenon, m.ni),
        _ => {}
    }
    let rn = m.rn;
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
    round(x, m)
}

#[cfg(test)]
mod tests {
    use super::*;

    const X: u8 = 64;
    const NI: u8 = 32;
    const UE: u8 = 16;
    const OE: u8 = 8;
    const S: u8 = 4;

    #[test]
    fn enabled_overflow_and_underflow_scale_the_exponent() {
        let r = eval(MUL, f(f64::MAX), 0, f(4.0), OE);
        assert_eq!(
            r as u64, 0x200F_FFFF_FFFF_FFFF,
            "2^1025 x (2 - ulp), exponent - 1536"
        );
        assert!(r & OX != 0 && r & FI == 0);
        let r = eval(MUL, f(f64::from(f32::MAX)), 0, f(2.0), OE | S);
        assert_eq!(val(r), f64::from(f32::MAX) * 2.0 / 2f64.powi(192));
        let r = eval(MUL, f(f64::MIN_POSITIVE), 0, f(0.5), UE);
        assert_eq!(r as u64, 0x6000_0000_0000_0000, "2^-1023, exponent + 1536");
        assert!(
            r & UX != 0 && r & FI == 0,
            "UE sets UX for an exact tiny result"
        );
        let r = eval(MUL, f(f64::MIN_POSITIVE), 0, f(0.5), 0);
        assert!(
            r & UX == 0,
            "without UE an exact tiny result is not an underflow"
        );
    }

    #[test]
    fn subnormal_products_and_quotients_flush_in_non_ieee_mode() {
        let min_normal = f64::MIN_POSITIVE.to_bits();
        for (op, a, b, c, format, gradual, flushed) in [
            // 2^-1022 * (3/8) = 3 * 2^-1025, an exact subnormal.
            (
                MUL,
                min_normal,
                0,
                0.375_f64.to_bits(),
                0,
                0x0006_0000_0000_0000,
                0,
            ),
            // -2^-1022 / 8 = -2^-1025; flushing preserves the sign.
            (
                DIV,
                min_normal | (1 << 63),
                8.0_f64.to_bits(),
                0,
                0,
                0x8002_0000_0000_0000,
                1 << 63,
            ),
            // 2^-126 * (5/16) = 5 * 2^-130, an exact single subnormal.
            (
                MUL,
                f64::from(f32::MIN_POSITIVE).to_bits(),
                0,
                0.3125_f64.to_bits(),
                S,
                f64::from(f32::from_bits(0x0028_0000)).to_bits(),
                0,
            ),
        ] {
            assert_eq!(eval(op, a, b, c, format) as u64, gradual);
            assert_eq!(eval(op, a, b, c, format | NI) as u64, flushed);
        }
    }

    #[test]
    fn non_ieee_underflow_is_detected_before_rounding_to_normal() {
        // (-2 * 2^-1022) * (1/2 - 2^-54) lies halfway between
        // -MIN_POSITIVE and the negative subnormal of greatest magnitude.
        let a = 0x8020_0000_0000_0000;
        let c = 0x3fdf_ffff_ffff_ffff;
        assert_eq!(eval(MUL, a, 0, c, 0) as u64, 0x8010_0000_0000_0000);
        assert_eq!(eval(MUL, a, 0, c, NI) as u64, 1 << 63);
    }

    #[test]
    fn ieee_mode_normalizes_a_subnormal_operand_before_multiplication() {
        // 2^-1038 is subnormal, but its product with 2^60 is a normal 2^-978.
        assert_eq!(
            eval(MUL, 0x0000_0010_0000_0000, 0, 0x43b0_0000_0000_0000, 0) as u64,
            0x02d0_0000_0000_0000
        );
    }

    /// Spot values of each CPU's estimates: the 750's computed by the
    /// hardware tests' own `frsqrte_expected` and `fres_expected`, Xenon's
    /// by RPCS3's tables and, for `frsqrte`, the values Xenia records.
    #[test]
    fn estimates_follow_each_cpu() {
        assert_eq!(val(eval(RSQRTE, 0, f(1.0), 0, X)), 0.970703125);
        assert_eq!(val(eval(RSQRTE, 0, f(0.5), 0, X)), 1.375);
        assert_eq!(val(eval(RSQRTE, 0, f(64.0), 0, X)), 0.121337890625);
        assert_eq!(val(eval(RSQRTE, 0, f(1.0), 0, 0)), 0.99981689453125);
        assert_eq!(val(eval(RSQRTE, 0, f(4.0), 0, 0)), 0.499908447265625);
        assert_eq!(val(eval(RES, 0, f(2.0), 0, NI)), 0.49993896484375);
        assert_eq!(val(eval(RES, 0, f(-2.0), 0, NI)), -0.49993896484375);
        assert_eq!(val(eval(RES, 0, f(1e-300), 0, NI)), f64::from(f32::MAX));
        assert_eq!(eval(RES, 0, f(1e38), 0, NI) as u64, 0);
        assert_eq!(
            val(eval(RES, 0, f(1e38), 0, 0)),
            f64::from(f32::from_bits(0x006ce609)),
            "a single subnormal without NI"
        );
        assert_eq!(val(eval(RES, 0, f(2.0), 0, X)), 0.498046875);
        assert!(eval(RES, 0, 1, 0, X) & RANGE != 0);
    }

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
