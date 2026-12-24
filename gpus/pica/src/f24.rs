//! The PICA200's 24-bit floats (1 sign, 7 exponent, 16 mantissa bits,
//! bias 63; 3dbrew "Floating-Point Behavior") and relift's reference
//! arithmetic on them.
//!
//! Registers hold f24 values in a 32-bit float container: every f24 value
//! (subnormals included) is an f32 normal or zero, so a register is the f32
//! bit pattern of its value. The translator and this module agree bit for
//! bit; the tests run both.

/// f32 bits of 1.0.
pub const ONE: u32 = 0x3f80_0000;
/// The NaN arithmetic produces (relift's choice: the page gives no
/// payload).
pub const NAN: u32 = 0x7fc0_0000;
pub const INF: u32 = 0x7f80_0000;
/// The smallest f32 exponent field of an f24 normal (2^-62).
pub const MIN_NORMAL_EXP: u32 = 127 - 62;
/// The first f32 exponent field past the f24 range (2^64).
pub const OVERFLOW_EXP: u32 = 127 + 64;

/// The f32 bits of an f24 encoding (the low 24 bits of `b`). The encoding
/// of -0 reads as +0: the PICA200 has no negative zero.
pub fn to_f32(b: u32) -> u32 {
    let s = (b >> 23 & 1) << 31;
    let e = b >> 16 & 0x7f;
    let m = b & 0xffff;
    match e {
        0x7f => s | INF | m << 7,
        0 if m == 0 => 0,
        0 => s | (m as f32 * 2f32.powi(-78)).to_bits(),
        _ => s | (e + 127 - 63) << 23 | m << 7,
    }
}

/// The f24 encoding of an f32 container value, if it holds one exactly.
pub fn from_f32(x: u32) -> Option<u32> {
    let s = x >> 31 << 23;
    let a = x & 0x7fff_ffff;
    let e = a >> 23;
    if a == 0 {
        return Some(0);
    }
    if e == 0xff {
        return (a & 0x7f == 0).then_some(s | 0x7f << 16 | (a & 0x7f_ffff) >> 7);
    }
    if a & 0x7f == 0 && (MIN_NORMAL_EXP..OVERFLOW_EXP).contains(&e) {
        return Some(s | (e + 63 - 127) << 16 | (a & 0x7f_ffff) >> 7);
    }
    let v = f32::from_bits(a) as f64 * 2f64.powi(78);
    (v.fract() == 0.0 && v < 65536.0).then_some(s | v as u32)
}

/// An exact value rounded to the nearest f24 (ties to even), then
/// flushed: results below 2^-62 are +0, past the largest f24 ±inf, and
/// -0 is +0. NaN gives [`NAN`].
pub fn round(v: f64) -> u32 {
    if v.is_nan() {
        return NAN;
    }
    if v.is_infinite() {
        return if v < 0.0 { INF | 1 << 31 } else { INF };
    }
    if v == 0.0 {
        return 0;
    }
    let a = v.abs();
    let mut e = a.log2().floor() as i32;
    if 2f64.powi(e) > a {
        e -= 1;
    } else if 2f64.powi(e + 1) <= a {
        e += 1;
    }
    let q = 2f64.powi(e - 16);
    let mut r = (a / q).round_ties_even() * q;
    if r >= 2f64.powi(e + 1) {
        r = 2f64.powi(e + 1);
    }
    let s = if v < 0.0 { 1u32 << 31 } else { 0 };
    if r < 2f64.powi(-62) {
        return 0;
    }
    if r >= 2f64.powi(64) {
        return s | INF;
    }
    s | (r as f32).to_bits()
}

/// An arithmetic input: f24 subnormals and zeros read as +0.
pub fn flush(x: u32) -> u32 {
    if x & 0x7fff_ffff < MIN_NORMAL_EXP << 23 {
        0
    } else {
        x
    }
}

fn f(x: u32) -> f64 {
    f64::from(f32::from_bits(x))
}

fn is_nan(x: u32) -> bool {
    x & 0x7fff_ffff > INF
}

/// MUL: zero times anything but NaN is +0 (inf included).
pub fn mul(a: u32, b: u32) -> u32 {
    let (a, b) = (flush(a), flush(b));
    if is_nan(a) || is_nan(b) {
        return NAN;
    }
    if a == 0 || b == 0 {
        return 0;
    }
    round(f(a) * f(b))
}

/// ADD.
pub fn add(a: u32, b: u32) -> u32 {
    let (a, b) = (flush(a), flush(b));
    round(f(a) + f(b))
}

/// The value of `x` as an f64.
pub fn value(x: u32) -> f64 {
    f(x)
}

/// A source negation: the sign flips, but zero stays +0.
pub fn neg(x: u32) -> u32 {
    if x & 0x7fff_ffff == 0 { 0 } else { x ^ 1 << 31 }
}
