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

/// The Cell PPE's `vrefp` estimate: base and step per 1/32 of the
/// significand (RPCS3's `ppu_vrefp_segments`; the same values as the
/// 750's `fres`).
const VREFP: [(u32, u32); 32] = [
    (0x7ff800, 0x3e1),
    (0x783800, 0x3a7),
    (0x70ea00, 0x371),
    (0x6a0800, 0x340),
    (0x638800, 0x313),
    (0x5d6200, 0x2ea),
    (0x579000, 0x2c4),
    (0x520800, 0x2a0),
    (0x4cc800, 0x27f),
    (0x47ca00, 0x261),
    (0x430800, 0x245),
    (0x3e8000, 0x22a),
    (0x3a2c00, 0x212),
    (0x360800, 0x1fb),
    (0x321400, 0x1e5),
    (0x2e4a00, 0x1d1),
    (0x2aa800, 0x1be),
    (0x272c00, 0x1ac),
    (0x23d600, 0x19b),
    (0x209e00, 0x18b),
    (0x1d8800, 0x17c),
    (0x1a9000, 0x16e),
    (0x17ae00, 0x15b),
    (0x14f800, 0x15b),
    (0x124400, 0x143),
    (0x0fbe00, 0x143),
    (0x0d3800, 0x12d),
    (0x0ade00, 0x12d),
    (0x088400, 0x11a),
    (0x065000, 0x11a),
    (0x041c00, 0x108),
    (0x020c00, 0x106),
];

/// The Cell PPE's `vrsqrtefp` estimate: base, step and a correction mask
/// per 1/16 of the significand for even, then odd exponents (RPCS3's
/// `ppu_vrsqrtefp_segments`).
const VRSQRTEFP: [(u32, u32, u32); 32] = [
    (0x34fd00, 0x568, 0x00),
    (0x2f9700, 0x4f3, 0x26),
    (0x2aa500, 0x48d, 0xc8),
    (0x261800, 0x435, 0xc8),
    (0x21e400, 0x3e7, 0x26),
    (0x1dfe00, 0x3a2, 0x88),
    (0x1a5c00, 0x365, 0xc8),
    (0x16f800, 0x32e, 0x22),
    (0x13ca00, 0x2fc, 0x00),
    (0x10ce00, 0x2d0, 0x00),
    (0x0dfe00, 0x2a8, 0x00),
    (0x0b5700, 0x283, 0x26),
    (0x08d400, 0x261, 0xc8),
    (0x067300, 0x243, 0x26),
    (0x043100, 0x226, 0x22),
    (0x020b00, 0x20b, 0x26),
    (0x7ff400, 0x7a4, 0x00),
    (0x785200, 0x700, 0x00),
    (0x715400, 0x670, 0x00),
    (0x6ae400, 0x5f2, 0x88),
    (0x64f200, 0x584, 0x00),
    (0x5f6e00, 0x524, 0x00),
    (0x5a4c00, 0x4cc, 0x00),
    (0x558000, 0x47e, 0x22),
    (0x510200, 0x43a, 0x88),
    (0x4cca00, 0x3fa, 0x88),
    (0x48d000, 0x3c2, 0x88),
    (0x450e00, 0x38e, 0x22),
    (0x418200, 0x35e, 0x22),
    (0x3e2400, 0x332, 0x88),
    (0x3af200, 0x30a, 0x88),
    (0x37e800, 0x2e6, 0x22),
];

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
fn vmx_estimate(kind: u64, x: u32, nj: bool) -> u32 {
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
        0 => {
            if exp == 0xFF {
                return sign;
            }
            if zero {
                return sign | INF;
            }
            let (base, step) = VREFP[(m >> 18) as usize];
            let mant = base - step * ((m >> 9) & 0x1FF);
            let r = 253 - e;
            if r >= 0xFF {
                sign | INF
            } else if r > 0 {
                sign | (r as u32) << 23 | mant
            } else if nj {
                sign
            } else {
                let full = mant | 0x80_0000;
                let sh = (1 - r) as u32;
                let half = 1u32 << (sh - 1);
                let rest = full & ((half << 1) - 1);
                let q = full >> sh;
                let up = rest > half || (rest == half && q & 1 == 1);
                sign | (q + u32::from(up))
            }
        }
        1 => {
            if exp == 0xFF {
                return if sign != 0 { QNAN } else { 0 };
            }
            if zero {
                return sign | INF;
            }
            if sign != 0 {
                return QNAN;
            }
            let (base, step, fix) = VRSQRTEFP[((e & 1) << 4) as usize | (m >> 19) as usize];
            let key = (m >> 9) & 0x3FF;
            let mant = base - ((step * key) >> 2) - ((fix >> (key & 7)) & 1);
            (((380 - e) >> 1) as u32) << 23 | mant
        }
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

/// The 750's `fres` estimate: base and step per 1/32 of the single
/// significand (`fres_expected` of Dolphin's hardware tests,
/// `Common/FloatUtils.h`; `cputest/reciprocal.cpp` checks it on the console
/// for every double whose low word is zero, which covers every index).
const RES_750: [(i64, i64); 32] = [
    (0xfff000, -0x3e1),
    (0xf07000, -0x3a7),
    (0xe1d400, -0x371),
    (0xd41000, -0x340),
    (0xc71000, -0x313),
    (0xbac400, -0x2ea),
    (0xaf2000, -0x2c4),
    (0xa41000, -0x2a0),
    (0x999000, -0x27f),
    (0x8f9400, -0x261),
    (0x861000, -0x245),
    (0x7d0000, -0x22a),
    (0x745800, -0x212),
    (0x6c1000, -0x1fb),
    (0x642800, -0x1e5),
    (0x5c9400, -0x1d1),
    (0x555000, -0x1be),
    (0x4e5800, -0x1ac),
    (0x47ac00, -0x19b),
    (0x413c00, -0x18b),
    (0x3b1000, -0x17c),
    (0x352000, -0x16e),
    (0x2f5c00, -0x15b),
    (0x29f000, -0x15b),
    (0x248800, -0x143),
    (0x1f7c00, -0x143),
    (0x1a7000, -0x12d),
    (0x15bc00, -0x12d),
    (0x110800, -0x11a),
    (0x0ca000, -0x11a),
    (0x083800, -0x108),
    (0x041800, -0x106),
];

/// The 750's `frsqrte` estimate: base and (negative) step per 1/16 of the
/// significand, for odd and even exponents (`frsqrte_expected` of Dolphin's
/// hardware tests, reordered as Dolphin's interpreter has it; checked on the
/// console by `cputest/reciprocal.cpp` for every double whose low word is
/// zero).
const RSQRTE_750: [(i64, i64); 32] = [
    (0x1a7e800, -0x568),
    (0x17cb800, -0x4f3),
    (0x1552800, -0x48d),
    (0x130c000, -0x435),
    (0x10f2000, -0x3e7),
    (0x0eff000, -0x3a2),
    (0x0d2e000, -0x365),
    (0x0b7c000, -0x32e),
    (0x09e5000, -0x2fc),
    (0x0867000, -0x2d0),
    (0x06ff000, -0x2a8),
    (0x05ab800, -0x283),
    (0x046a000, -0x261),
    (0x0339800, -0x243),
    (0x0218800, -0x226),
    (0x0105800, -0x20b),
    (0x3ffa000, -0x7a4),
    (0x3c29000, -0x700),
    (0x38aa000, -0x670),
    (0x3572000, -0x5f2),
    (0x3279000, -0x584),
    (0x2fb7000, -0x524),
    (0x2d26000, -0x4cc),
    (0x2ac0000, -0x47e),
    (0x2881000, -0x43a),
    (0x2665000, -0x3fa),
    (0x2468000, -0x3c2),
    (0x2287000, -0x38e),
    (0x20c1000, -0x35e),
    (0x1f12000, -0x332),
    (0x1d79000, -0x30a),
    (0x1bf4000, -0x2e6),
];

/// Xenon's `fres` significands by the top 7 bits of the operand's (the
/// Cell PPE's, from RPCS3's `ppu_fres_mantissas`; Xenon's core is the same
/// IBM design).
const RES_XENON: [u32; 128] = [
    0x7f0000, 0x7d0800, 0x7b1800, 0x793000, 0x775000, 0x757000, 0x73a000, 0x71e000, 0x700000,
    0x6e4000, 0x6ca000, 0x6ae000, 0x694000, 0x678000, 0x660000, 0x646000, 0x62c000, 0x614000,
    0x5fc000, 0x5e4000, 0x5cc000, 0x5b4000, 0x59c000, 0x584000, 0x570000, 0x558000, 0x540000,
    0x52c000, 0x518000, 0x500000, 0x4ec000, 0x4d8000, 0x4c0000, 0x4b0000, 0x498000, 0x488000,
    0x474000, 0x460000, 0x44c000, 0x438000, 0x428000, 0x418000, 0x400000, 0x3f0000, 0x3e0000,
    0x3d0000, 0x3bc000, 0x3ac000, 0x398000, 0x388000, 0x378000, 0x368000, 0x358000, 0x348000,
    0x338000, 0x328000, 0x318000, 0x308000, 0x2f8000, 0x2ec000, 0x2e0000, 0x2d0000, 0x2c0000,
    0x2b0000, 0x2a0000, 0x298000, 0x288000, 0x278000, 0x26c000, 0x260000, 0x250000, 0x244000,
    0x238000, 0x228000, 0x220000, 0x210000, 0x200000, 0x1f8000, 0x1e8000, 0x1e0000, 0x1d0000,
    0x1c8000, 0x1b8000, 0x1b0000, 0x1a0000, 0x198000, 0x190000, 0x180000, 0x178000, 0x168000,
    0x160000, 0x158000, 0x148000, 0x140000, 0x138000, 0x128000, 0x120000, 0x118000, 0x108000,
    0x100000, 0x0f8000, 0x0f0000, 0x0e0000, 0x0d8000, 0x0d0000, 0x0c8000, 0x0b8000, 0x0b0000,
    0x0a8000, 0x0a0000, 0x098000, 0x090000, 0x080000, 0x078000, 0x070000, 0x068000, 0x060000,
    0x058000, 0x050000, 0x048000, 0x040000, 0x038000, 0x030000, 0x028000, 0x020000, 0x018000,
    0x010000, 0x000000,
];

/// Xenon's `frsqrte` high fraction bits by the exponent's low bit and the
/// top 3 bits of the significand (the Cell PPE's, from RPCS3's
/// `ppu_frsqrte_mantissas`; they give the two values Xenia's disabled
/// `instr_frsqrte.s` records as Xenon's, 0.9707 for 1.0 and 1.375 for 0.5).
const RSQRTE_XENON: [u64; 16] = [
    0xf1000, 0xd8000, 0xc0000, 0xa8000, 0x98000, 0x88000, 0x80000, 0x70000, 0x60000, 0x4c000,
    0x3c000, 0x30000, 0x20000, 0x18000, 0x10000, 0x08000,
];

/// The 750's `fres` of the finite nonzero `b` under NI (`fres_expected`
/// of Dolphin's hardware tests). The console test runs with NI = 1; the
/// NI = 0 range, where large operands give single subnormals, is the same
/// model's and is not checked on the console.
fn res_750(b: u64, ni: bool) -> u128 {
    let sign = (b >> 32) as u32 & 0x8000_0000;
    let dexp = (b >> 52) & 0x7FF;
    let single = |bits: u32| u128::from(f64::from(f32::from_bits(bits)).to_bits());
    if dexp <= 0x37E {
        return single(sign | 0x7F7F_FFFF);
    }
    let max = if ni { 0x47D } else { 0x494 };
    if dexp >= max {
        return u128::from(b & (1 << 63));
    }
    let m = ((b >> 29) & 0x7F_FFFF) as i64;
    let e = 253 - (dexp as i64 - 0x380);
    let (base, step) = RES_750[(m >> 18) as usize];
    let nm = ((base + step * ((m >> 8) & 0x3FF)) as u32) >> 1;
    let bits = if e <= 0 {
        if ni {
            sign
        } else {
            sign | (((1u32 << 23) | nm) >> (1 + (-e) as u32))
        }
    } else {
        sign | ((e as u32) << 23) | nm
    };
    single(bits)
}

/// The 750's `frsqrte` of the positive finite nonzero `b`.
fn rsqrte_750(b: u64) -> u128 {
    let mut mant = (b & ((1 << 52) - 1)) as i64;
    let mut exp = (b & (0x7FF << 52)) as i64;
    if exp == 0 {
        loop {
            exp -= 1 << 52;
            mant <<= 1;
            if mant & (1 << 52) != 0 {
                break;
            }
        }
        mant &= (1 << 52) - 1;
        exp += 1 << 52;
    }
    let lsb = exp & (1 << 52);
    let e = ((0x3FFi64 << 52) - ((exp - (0x3FEi64 << 52)) / 2)) & (0x7FF << 52);
    let i = (lsb | mant) >> 37;
    let (base, dec) = RSQRTE_750[(i / 2048) as usize];
    u128::from((e | ((base + dec * (i % 2048)) << 26)) as u64)
}

/// Xenon's `fres` of the finite nonzero `b`, or [`RANGE`] where no source
/// gives the CPU's value: double subnormals, and operands whose estimate
/// is not a normal single.
fn res_xenon(b: u64) -> u128 {
    let sign = b & (1 << 63);
    let e = (b >> 52) & 0x7FF;
    if !(0x37F..=0x47C).contains(&e) {
        return RANGE;
    }
    let i = ((b >> 45) & 0x7F) as usize;
    u128::from(sign | ((0x7FD - e) << 52) | (u64::from(RES_XENON[i]) << 29))
}

/// Xenon's `frsqrte` of the positive finite nonzero `b`, or [`RANGE`] for a
/// subnormal, where no source gives the CPU's value.
fn rsqrte_xenon(b: u64) -> u128 {
    let e = (b >> 52) & 0x7FF;
    if e == 0 {
        return RANGE;
    }
    let exp = 0x3FE0_0000u64.wrapping_sub(((e + 0x1C01) >> 1) << 20) & 0xFFFF_FFFF;
    let idx = 8 ^ ((b >> 49) & 0xF) as usize;
    u128::from((RSQRTE_XENON[idx] | exp) << 32)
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
        VEST => return u128::from(vmx_estimate(a, b as u32, m.ni)),
        HALF if a == 0 => return u128::from(half_of(b as u32)),
        HALF => return u128::from(single_of_half(b as u16)),
        RINT if (b >> 52) & 0x7FF == 0x7FF => return 0,
        RINT => return u128::from(rint(b, m.rn)),
        RES | RSQRTE if b << 1 == 0 || (b >> 52) & 0x7FF == 0x7FF => return 0,
        RES if xenon => return res_xenon(b),
        RES => return res_750(b, m.ni),
        RSQRTE if xenon => return rsqrte_xenon(b),
        RSQRTE => return rsqrte_750(b),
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
