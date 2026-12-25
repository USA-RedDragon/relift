//! The VFP floating-point cut of the ARMv6K templates: the sail-arm
//! functions `FPAdd`, `FPSub`, `FPMul`, `FPDiv`, `FPSqrt`, `FPCompare`,
//! `FPConvert`, `FPToFixed` and `FixedToFP` (with no fraction bits) as IR,
//! for the FPSCR value the instruction reads at run time.
//!
//! Sail computes these on reals and rounds with `FPRoundBase`; here the
//! same steps run on integers: the operands are unpacked (a denormal is the
//! zero of its sign under FPSCR.FZ, raising IDC), NaNs are processed as
//! `FPProcessNaNs` does (the first signaling NaN, else the first quiet one,
//! quieted; the default NaN under FPSCR.DN; IOC for a signaling one), and a
//! finite result is the exact significand in 128 bits (sums aligned with a
//! sticky bit, products whole, quotients with the remainder as a sticky
//! bit) rounded by FPSCR.RMode. Tininess is detected before rounding; under
//! FZ a tiny result is the zero of its sign and raises UFC only, as
//! `FPRoundBase` has it for AArch32. The square root is the host's
//! nearest-even one, checked exactly against the operand in integers and
//! moved by one unit for the directed modes.
//!
//! Every operation gives its result and the FPSCR cumulative bits it
//! raises (IOC, DZC, OFC, UFC, IXC, IDC); the trap enables never trap (the
//! VFP11 would bounce the instruction to support code).

use relift_ir::{BinOp, Builder, CmpOp, FpOp, UnOp, Value, Width};

/// Invalid operation.
pub const IOC: u128 = 0x01;
/// Division by zero.
pub const DZC: u128 = 0x02;
/// Overflow.
pub const OFC: u128 = 0x04;
/// Underflow.
pub const UFC: u128 = 0x08;
/// Inexact.
pub const IXC: u128 = 0x10;
/// Input denormal (flushed to zero under FZ).
pub const IDC: u128 = 0x80;

/// FPSCR.RMode: round to nearest, ties to even.
const RN: u128 = 0;
/// Toward plus infinity.
const RP: u128 = 1;
/// Toward minus infinity.
const RM: u128 = 2;

const W128: Width = Width::W128;

/// The FPSCR mode an operation runs in.
#[derive(Clone, Copy, Debug)]
pub struct Mode {
    /// FPSCR.RMode (bits 23 and 22).
    pub rmode: Value,
    /// FPSCR.FZ (bit 24).
    pub fz: Value,
    /// FPSCR.DN (bit 25).
    pub dn: Value,
}

impl Mode {
    /// The mode of the FPSCR value `fpscr` (32 bits or more).
    pub fn of(b: &mut Builder, fpscr: Value) -> Mode {
        Mode {
            rmode: b.extract(fpscr, 22, Width::new(2)),
            fz: b.extract(fpscr, 24, Width::W1),
            dn: b.extract(fpscr, 25, Width::W1),
        }
    }

    /// The same mode with rounding to nearest, ties to even.
    pub fn nearest(self, b: &mut Builder) -> Mode {
        Mode {
            rmode: b.konst(Width::new(2), 0),
            ..self
        }
    }

    /// The same mode with rounding toward zero (VCVT to an integer).
    pub fn toward_zero(self, b: &mut Builder) -> Mode {
        Mode {
            rmode: b.konst(Width::new(2), 3),
            ..self
        }
    }
}

/// The cumulative bits an operation raises, as a 32-bit value.
struct Flags(Option<Value>);

impl Flags {
    fn new() -> Flags {
        Flags(None)
    }

    /// Raises `bits` when `c` is 1.
    fn add(&mut self, b: &mut Builder, c: Value, bits: u128) {
        let k = b.konst(Width::W32, bits);
        let z = b.konst(Width::W32, 0);
        let f = b.select(c, k, z);
        self.0 = Some(match self.0 {
            Some(x) => b.or(x, f),
            None => f,
        });
    }

    /// Raises `other`'s bits too.
    fn merge(&mut self, b: &mut Builder, other: Value) {
        self.0 = Some(match self.0 {
            Some(x) => b.or(x, other),
            None => other,
        });
    }

    fn value(self, b: &mut Builder) -> Value {
        match self.0 {
            Some(v) => v,
            None => b.konst(Width::W32, 0),
        }
    }
}

/// One operand, unpacked.
struct Un {
    /// The operand's bits as given.
    bits: Value,
    /// Its sign.
    sign: Value,
    nan: Value,
    snan: Value,
    inf: Value,
    /// Zero, or a denormal flushed under FZ.
    zero: Value,
    /// The significand (the integer bit included), zero for a zero.
    sig: Value,
    /// The exponent of the significand's lowest bit, as a signed 32-bit
    /// value: the operand is `sig * 2^ex`.
    ex: Value,
}

/// A binary floating-point format of 32 or 64 bits.
#[derive(Clone, Copy, Debug)]
pub struct Vfp {
    w: u32,
    e: u32,
    f: u32,
}

fn k32(b: &mut Builder, v: i64) -> Value {
    b.konst(Width::W32, u128::from(v as u32))
}

fn k128(b: &mut Builder, v: u128) -> Value {
    b.konst(W128, v)
}

fn bit_is(b: &mut Builder, x: Value, v: u128) -> Value {
    let w = b.width(x);
    let k = b.konst(w, v);
    b.cmp(CmpOp::Eq, x, k)
}

fn is_zero(b: &mut Builder, x: Value) -> Value {
    bit_is(b, x, 0)
}

fn nonzero(b: &mut Builder, x: Value) -> Value {
    let w = b.width(x);
    let k = b.konst(w, 0);
    b.cmp(CmpOp::Ne, x, k)
}

/// `x << n` and `x >> n` of a 128-bit `x` by a 32-bit `n`.
fn shl(b: &mut Builder, x: Value, n: Value) -> Value {
    let n = b.zext(n, W128);
    b.bin(BinOp::Shl, x, n)
}

fn shr(b: &mut Builder, x: Value, n: Value) -> Value {
    let n = b.zext(n, W128);
    b.bin(BinOp::LShr, x, n)
}

/// `min(n, cap)` of a 32-bit `n` read as unsigned.
fn umin(b: &mut Builder, n: Value, cap: i64) -> Value {
    let c = k32(b, cap);
    let big = b.cmp(CmpOp::Ult, c, n);
    b.select(big, c, n)
}

/// The increment rounding adds to a truncated magnitude whose lowest kept
/// bit is `lsb`, with the guard bit `g` and the bits below it `rest`.
fn round_up(b: &mut Builder, m: Mode, sign: Value, lsb: Value, g: Value, rest: Value) -> Value {
    let inexact = b.or(g, rest);
    let tie = b.or(rest, lsb);
    let rn = b.and(g, tie);
    let pos = b.not(sign);
    let rp = b.and(inexact, pos);
    let rm = b.and(inexact, sign);
    let is_rn = bit_is(b, m.rmode, RN);
    let is_rp = bit_is(b, m.rmode, RP);
    let is_rm = bit_is(b, m.rmode, RM);
    let zero = b.konst(Width::W1, 0);
    let r = b.select(is_rm, rm, zero);
    let r = b.select(is_rp, rp, r);
    b.select(is_rn, rn, r)
}

impl Vfp {
    /// The format of `w` bits (32 or 64).
    pub fn new(w: u32) -> Vfp {
        match w {
            32 => Vfp { w, e: 8, f: 23 },
            64 => Vfp { w, e: 11, f: 52 },
            _ => panic!("no VFP format of {w} bits"),
        }
    }

    fn width(&self) -> Width {
        Width::new(self.w)
    }

    fn bias(&self) -> i64 {
        (1 << (self.e - 1)) - 1
    }

    fn sign_bit(&self) -> u128 {
        1 << (self.w - 1)
    }

    fn inf_bits(&self) -> u128 {
        ((1u128 << self.e) - 1) << self.f
    }

    fn quiet_bit(&self) -> u128 {
        1 << (self.f - 1)
    }

    fn k(&self, b: &mut Builder, v: u128) -> Value {
        b.konst(self.width(), v)
    }

    /// The default NaN.
    fn default_nan(&self, b: &mut Builder) -> Value {
        self.k(b, self.inf_bits() | self.quiet_bit())
    }

    /// The zero or infinity of sign `s`.
    fn signed(&self, b: &mut Builder, s: Value, magnitude: u128) -> Value {
        let m = self.k(b, magnitude);
        let sb = b.zext(s, self.width());
        let sh = self.k(b, u128::from(self.w - 1));
        let sb = b.bin(BinOp::Shl, sb, sh);
        b.or(m, sb)
    }

    /// `x` unpacked, its denormal flushed under FZ (raising IDC).
    fn unpack(&self, b: &mut Builder, x: Value, m: Mode, fl: &mut Flags) -> Un {
        let sign = b.extract(x, self.w - 1, Width::W1);
        let exp = b.extract(x, self.f, Width::new(self.e));
        let frac = b.extract(x, 0, Width::new(self.f));
        let exp_zero = is_zero(b, exp);
        let exp_ones = bit_is(b, exp, (1 << self.e) - 1);
        let frac_zero = is_zero(b, frac);
        let frac_nz = b.not(frac_zero);
        let quiet = b.extract(x, self.f - 1, Width::W1);
        let nan = b.and(exp_ones, frac_nz);
        let nq = b.not(quiet);
        let snan = b.and(nan, nq);
        let inf = b.and(exp_ones, frac_zero);
        let den = b.and(exp_zero, frac_nz);
        let flushed = b.and(den, m.fz);
        fl.add(b, flushed, IDC);
        let z0 = b.and(exp_zero, frac_zero);
        let zero = b.or(z0, flushed);
        let frac128 = b.zext(frac, W128);
        let hidden = k128(b, 1 << self.f);
        let with_hidden = b.or(frac128, hidden);
        let sig = b.select(exp_zero, frac128, with_hidden);
        let z = k128(b, 0);
        let sig = b.select(zero, z, sig);
        let exp32 = b.zext(exp, Width::W32);
        let one = k32(b, 1);
        let e1 = b.select(exp_zero, one, exp32);
        let off = k32(b, -(self.bias() + i64::from(self.f)));
        let ex = b.add(e1, off);
        Un {
            bits: x,
            sign,
            nan,
            snan,
            inf,
            zero,
            sig,
            ex,
        }
    }

    /// `x` quieted.
    fn quieted(&self, b: &mut Builder, x: Value) -> Value {
        let q = self.k(b, self.quiet_bit());
        b.or(x, q)
    }

    /// `FPProcessNaNs` over `ops` in order: whether one is a NaN, and the
    /// result then (the default NaN under DN). Raises IOC for a signaling
    /// NaN.
    fn nans(&self, b: &mut Builder, ops: &[&Un], m: Mode, fl: &mut Flags) -> (Value, Value) {
        let mut out = self.default_nan(b);
        for u in ops.iter().rev() {
            out = b.select(u.nan, u.bits, out);
        }
        for u in ops.iter().rev() {
            let q = self.quieted(b, u.bits);
            out = b.select(u.snan, q, out);
        }
        let mut any = ops[0].nan;
        let mut sig = ops[0].snan;
        for u in &ops[1..] {
            any = b.or(any, u.nan);
            sig = b.or(sig, u.snan);
        }
        fl.add(b, sig, IOC);
        let out = self.quieted(b, out);
        let d = self.default_nan(b);
        let out = b.select(m.dn, d, out);
        (any, out)
    }

    /// The finite nonzero value `(-1)^sign * sig * 2^ex` (`sig` 128 bits,
    /// not zero; `ex` signed 32 bits) rounded to this format by `m`, as
    /// `FPRoundBase` rounds for AArch32.
    fn round_pack(
        &self,
        b: &mut Builder,
        sign: Value,
        ex: Value,
        sig: Value,
        m: Mode,
    ) -> (Value, Value) {
        let mut fl = Flags::new();
        let lz = b.un(UnOp::Clz, sig);
        let lz = b.trunc(lz, Width::W32);
        let norm = shl(b, sig, lz);
        let k127 = k32(b, 127);
        let e0 = b.add(ex, k127);
        let e = b.sub(e0, lz);
        let emin = k32(b, 1 - self.bias());
        let tiny = b.cmp(CmpOp::Slt, e, emin);
        let below = b.sub(emin, e);
        let zero32 = k32(b, 0);
        let below = b.select(tiny, below, zero32);
        let below = umin(b, below, 200);
        let drop0 = k32(b, 127 - i64::from(self.f));
        let total = b.add(drop0, below);
        let total = umin(b, total, 129);
        let kept = shr(b, norm, total);
        let one = k32(b, 1);
        let gpos = b.sub(total, one);
        let gword = shr(b, norm, gpos);
        let g = b.trunc(gword, Width::W1);
        let one128 = k128(b, 1);
        let gm = shl(b, one128, gpos);
        let low = b.sub(gm, one128);
        let rest = b.and(norm, low);
        let rest = nonzero(b, rest);
        let lsb = b.trunc(kept, Width::W1);
        let inc = round_up(b, m, sign, lsb, g, rest);
        let inexact = b.or(g, rest);
        let inc128 = b.zext(inc, W128);
        let m2 = b.add(kept, inc128);
        let carry = bit_is(b, m2, 1 << (self.f + 1));
        let half = shr(b, m2, one);
        let m3 = b.select(carry, half, m2);
        let e1 = b.add(e, one);
        let e2 = b.select(carry, e1, e);
        let kb = k32(b, self.bias());
        let biased = b.add(e2, kb);
        let max_e = k32(b, (1 << self.e) - 1);
        let ovf0 = b.cmp(CmpOp::Sle, max_e, biased);
        let nt = b.not(tiny);
        let overflow = b.and(ovf0, nt);
        let fmask = k128(b, (1 << self.f) - 1);
        let frac = b.and(m3, fmask);
        let frac = b.trunc(frac, self.width());
        let bexp = b.zext(biased, Width::W64);
        let bexp = if self.w == 64 {
            bexp
        } else {
            b.trunc(bexp, self.width())
        };
        let fsh = self.k(b, u128::from(self.f));
        let bexp = b.bin(BinOp::Shl, bexp, fsh);
        let zero_s = self.signed(b, sign, 0);
        let normal = b.or(bexp, frac);
        let normal = b.or(normal, zero_s);
        let dfr = b.trunc(m2, self.width());
        let denormal = b.or(dfr, zero_s);
        let is_rn = bit_is(b, m.rmode, RN);
        let is_rp = bit_is(b, m.rmode, RP);
        let is_rm = bit_is(b, m.rmode, RM);
        let pos = b.not(sign);
        let up = b.and(is_rp, pos);
        let down = b.and(is_rm, sign);
        let to_inf = b.or(is_rn, up);
        let to_inf = b.or(to_inf, down);
        let inf = self.signed(b, sign, self.inf_bits());
        let maxf = self.signed(b, sign, self.inf_bits() - 1);
        let ovf = b.select(to_inf, inf, maxf);
        let flush = b.and(tiny, m.fz);
        let r = b.select(tiny, denormal, normal);
        let r = b.select(overflow, ovf, r);
        let r = b.select(flush, zero_s, r);
        let nf = b.not(flush);
        let ixc = b.or(inexact, overflow);
        let ixc = b.and(ixc, nf);
        fl.add(b, ixc, IXC);
        fl.add(b, overflow, OFC);
        let uf = b.and(tiny, inexact);
        let uf = b.or(uf, flush);
        fl.add(b, uf, UFC);
        (r, fl.value(b))
    }

    /// `FPAdd`, or `FPSub` when `sub`.
    pub fn add(&self, b: &mut Builder, x: Value, y: Value, sub: bool, m: Mode) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        let uy = self.unpack(b, y, m, &mut fl);
        let (any_nan, nan) = self.nans(b, &[&ux, &uy], m, &mut fl);
        let sy = if sub { b.not(uy.sign) } else { uy.sign };
        let sx = ux.sign;
        let diff_sign = b.xor(sx, sy);
        let both_inf = b.and(ux.inf, uy.inf);
        let invalid = b.and(both_inf, diff_sign);
        let inf_x = self.signed(b, sx, self.inf_bits());
        let inf_y = self.signed(b, sy, self.inf_bits());
        let inf_r = b.select(ux.inf, inf_x, inf_y);
        let any_inf = b.or(ux.inf, uy.inf);
        let ax = self.abs_flushed(b, &ux);
        let ay = self.abs_flushed(b, &uy);
        let x_big = b.cmp(CmpOp::Ule, ay, ax);
        let big_sig = b.select(x_big, ux.sig, uy.sig);
        let big_ex = b.select(x_big, ux.ex, uy.ex);
        let big_s = b.select(x_big, sx, sy);
        let small_sig = b.select(x_big, uy.sig, ux.sig);
        let small_ex = b.select(x_big, uy.ex, ux.ex);
        let room = k32(b, 125 - i64::from(self.f));
        let bs = shl(b, big_sig, room);
        let ss = shl(b, small_sig, room);
        let d = b.sub(big_ex, small_ex);
        let d = umin(b, d, 128);
        let ss_al = shr(b, ss, d);
        let one128 = k128(b, 1);
        let dm = shl(b, one128, d);
        let dm = b.sub(dm, one128);
        let lost = b.and(ss, dm);
        let lost = nonzero(b, lost);
        let jam = b.zext(lost, W128);
        let ss_al = b.or(ss_al, jam);
        let sum = b.add(bs, ss_al);
        let dif = b.sub(bs, ss_al);
        let r = b.select(diff_sign, dif, sum);
        let exact_zero = is_zero(b, r);
        let ex = b.sub(big_ex, room);
        let one = k128(b, 1);
        let r1 = b.select(exact_zero, one, r);
        let (packed, pf) = self.round_pack(b, big_s, ex, r1, m);
        let both_zero = b.and(ux.zero, uy.zero);
        let same = b.not(diff_sign);
        let keep = b.and(both_zero, same);
        let is_rm = bit_is(b, m.rmode, RM);
        let zs = b.select(keep, sx, is_rm);
        let zero = self.signed(b, zs, 0);
        let fin = b.select(exact_zero, zero, packed);
        let nz = b.not(exact_zero);
        let finite = b.not(any_inf);
        let fin_flags = b.and(nz, finite);
        let nn = b.not(any_nan);
        let fin_flags = b.and(fin_flags, nn);
        let z32 = k32(b, 0);
        let pf = b.select(fin_flags, pf, z32);
        fl.merge(b, pf);
        let dn = self.default_nan(b);
        let r = b.select(any_inf, inf_r, fin);
        let r = b.select(invalid, dn, r);
        let ni = b.and(invalid, nn);
        fl.add(b, ni, IOC);
        let r = b.select(any_nan, nan, r);
        (r, fl.value(b))
    }

    /// The magnitude of `u` with a flushed denormal as zero.
    fn abs_flushed(&self, b: &mut Builder, u: &Un) -> Value {
        let mk = self.k(b, self.sign_bit() - 1);
        let a = b.and(u.bits, mk);
        let z = self.k(b, 0);
        b.select(u.zero, z, a)
    }

    /// `FPMul`.
    pub fn mul(&self, b: &mut Builder, x: Value, y: Value, m: Mode) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        let uy = self.unpack(b, y, m, &mut fl);
        let (any_nan, nan) = self.nans(b, &[&ux, &uy], m, &mut fl);
        let s = b.xor(ux.sign, uy.sign);
        let a = b.and(ux.inf, uy.zero);
        let c = b.and(ux.zero, uy.inf);
        let invalid = b.or(a, c);
        let any_inf = b.or(ux.inf, uy.inf);
        let any_zero = b.or(ux.zero, uy.zero);
        let p = b.bin(BinOp::Mul, ux.sig, uy.sig);
        let ex = b.add(ux.ex, uy.ex);
        let one = k128(b, 1);
        let p1 = b.select(any_zero, one, p);
        let (packed, pf) = self.round_pack(b, s, ex, p1, m);
        let special = b.or(any_inf, any_zero);
        let special = b.or(special, any_nan);
        let ns = b.not(special);
        let z32 = k32(b, 0);
        let pf = b.select(ns, pf, z32);
        fl.merge(b, pf);
        let inf = self.signed(b, s, self.inf_bits());
        let zero = self.signed(b, s, 0);
        let r = b.select(any_zero, zero, packed);
        let r = b.select(any_inf, inf, r);
        let dn = self.default_nan(b);
        let r = b.select(invalid, dn, r);
        let nn = b.not(any_nan);
        let ni = b.and(invalid, nn);
        fl.add(b, ni, IOC);
        let r = b.select(any_nan, nan, r);
        (r, fl.value(b))
    }

    /// `sig` shifted so its leading bit is bit `f`, and `ex` lowered to
    /// match (`sig` not zero).
    fn normalize(&self, b: &mut Builder, sig: Value, ex: Value) -> (Value, Value) {
        let lz = b.un(UnOp::Clz, sig);
        let lz = b.trunc(lz, Width::W32);
        let top = k32(b, 127 - i64::from(self.f));
        let n = b.sub(lz, top);
        (shl(b, sig, n), b.sub(ex, n))
    }

    /// `FPDiv`.
    pub fn div(&self, b: &mut Builder, x: Value, y: Value, m: Mode) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        let uy = self.unpack(b, y, m, &mut fl);
        let (any_nan, nan) = self.nans(b, &[&ux, &uy], m, &mut fl);
        let s = b.xor(ux.sign, uy.sign);
        let ii = b.and(ux.inf, uy.inf);
        let zz = b.and(ux.zero, uy.zero);
        let invalid = b.or(ii, zz);
        let nx0 = b.not(ux.zero);
        let nxi = b.not(ux.inf);
        let fin_x = b.and(nx0, nxi);
        let divz = b.and(fin_x, uy.zero);
        let to_inf = b.or(ux.inf, uy.zero);
        let to_zero = b.or(ux.zero, uy.inf);
        let one = k128(b, 1);
        let xs = b.select(ux.zero, one, ux.sig);
        let ys = b.select(uy.zero, one, uy.sig);
        let (xn, xe) = self.normalize(b, xs, ux.ex);
        let (yn, ye) = self.normalize(b, ys, uy.ex);
        let up = k32(b, 127 - i64::from(self.f));
        let num = shl(b, xn, up);
        let q = b.bin(BinOp::UDiv, num, yn);
        let rem = b.bin(BinOp::URem, num, yn);
        let sticky = nonzero(b, rem);
        let sticky = b.zext(sticky, W128);
        let q = b.or(q, sticky);
        let e0 = b.sub(xe, ye);
        let ex = b.sub(e0, up);
        let (packed, pf) = self.round_pack(b, s, ex, q, m);
        let special = b.or(to_inf, to_zero);
        let special = b.or(special, any_nan);
        let ns = b.not(special);
        let z32 = k32(b, 0);
        let pf = b.select(ns, pf, z32);
        fl.merge(b, pf);
        let inf = self.signed(b, s, self.inf_bits());
        let zero = self.signed(b, s, 0);
        let r = b.select(to_zero, zero, packed);
        let r = b.select(to_inf, inf, r);
        let dn = self.default_nan(b);
        let r = b.select(invalid, dn, r);
        let nn = b.not(any_nan);
        let ni = b.and(invalid, nn);
        fl.add(b, ni, IOC);
        let dz = b.and(divz, nn);
        fl.add(b, dz, DZC);
        let r = b.select(any_nan, nan, r);
        (r, fl.value(b))
    }

    /// `FPSqrt`.
    pub fn sqrt(&self, b: &mut Builder, x: Value, m: Mode) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        let (any_nan, nan) = self.nans(b, &[&ux], m, &mut fl);
        let nz = b.not(ux.zero);
        let neg = b.and(ux.sign, nz);
        let invalid = neg;
        let zero = self.signed(b, ux.sign, 0);
        let xin = b.select(ux.zero, zero, x);
        let s = b.fp(FpOp::Sqrt, &[xin], self.width());
        let no_fz = Mode {
            fz: b.konst(Width::W1, 0),
            ..m
        };
        let us = self.unpack(b, s, no_fz, &mut Flags::new());
        let ms2 = b.bin(BinOp::Mul, us.sig, us.sig);
        let es2 = b.add(us.ex, us.ex);
        let t = b.sub(ux.ex, es2);
        let zero32 = k32(b, 0);
        let tneg = b.cmp(CmpOp::Slt, t, zero32);
        let nt = b.sub(zero32, t);
        let tl = b.select(tneg, nt, zero32);
        let tr = b.select(tneg, zero32, t);
        let tl = umin(b, tl, 128);
        let tr = umin(b, tr, 128);
        let lhs = shl(b, ms2, tl);
        let rhs = shl(b, ux.sig, tr);
        let gt = b.cmp(CmpOp::Ult, rhs, lhs);
        let lt = b.cmp(CmpOp::Ult, lhs, rhs);
        let inexact = b.or(gt, lt);
        let is_rp = bit_is(b, m.rmode, RP);
        let is_rn = bit_is(b, m.rmode, RN);
        let not_rn = b.not(is_rn);
        let not_rp = b.not(is_rp);
        let dn_mode = b.and(not_rn, not_rp);
        let down = b.and(dn_mode, gt);
        let up = b.and(is_rp, lt);
        let one = self.k(b, 1);
        let sm = b.sub(s, one);
        let sp = b.add(s, one);
        let r = b.select(down, sm, s);
        let r = b.select(up, sp, r);
        let special = b.or(ux.zero, ux.inf);
        let special = b.or(special, neg);
        let special = b.or(special, any_nan);
        let ns = b.not(special);
        let ixc = b.and(inexact, ns);
        fl.add(b, ixc, IXC);
        let r = b.select(special, x, r);
        let r = b.select(ux.zero, zero, r);
        let dn = self.default_nan(b);
        let r = b.select(invalid, dn, r);
        let nn = b.not(any_nan);
        let ni = b.and(invalid, nn);
        fl.add(b, ni, IOC);
        let r = b.select(any_nan, nan, r);
        (r, fl.value(b))
    }

    /// `FPCompare`: NZCV as four bits; `signal` (VCMPE) raises IOC for any
    /// NaN, else only for a signaling one.
    pub fn compare(
        &self,
        b: &mut Builder,
        x: Value,
        y: Value,
        signal: bool,
        m: Mode,
    ) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        let uy = self.unpack(b, y, m, &mut fl);
        let un = b.or(ux.nan, uy.nan);
        let ioc = if signal { un } else { b.or(ux.snan, uy.snan) };
        fl.add(b, ioc, IOC);
        let both_zero = b.and(ux.zero, uy.zero);
        let fx = self.flushed_bits(b, &ux);
        let fy = self.flushed_bits(b, &uy);
        let same = b.cmp(CmpOp::Eq, fx, fy);
        let eq = b.or(same, both_zero);
        let kx = self.order_key(b, fx);
        let ky = self.order_key(b, fy);
        let lt = b.cmp(CmpOp::Ult, kx, ky);
        let w4 = Width::new(4);
        let gt_k = b.konst(w4, 0b0010);
        let lt_k = b.konst(w4, 0b1000);
        let eq_k = b.konst(w4, 0b0110);
        let un_k = b.konst(w4, 0b0011);
        let r = b.select(lt, lt_k, gt_k);
        let r = b.select(eq, eq_k, r);
        let r = b.select(un, un_k, r);
        (r, fl.value(b))
    }

    /// The operand's bits with a flushed denormal as the zero of its sign.
    fn flushed_bits(&self, b: &mut Builder, u: &Un) -> Value {
        let z = self.signed(b, u.sign, 0);
        b.select(u.zero, z, u.bits)
    }

    /// A key whose unsigned order is the order of the non-NaN values.
    fn order_key(&self, b: &mut Builder, x: Value) -> Value {
        let s = self.k(b, self.sign_bit());
        let sb = b.and(x, s);
        let z = self.k(b, 0);
        let neg = b.cmp(CmpOp::Ne, sb, z);
        let nx = b.not(x);
        let px = b.or(x, s);
        b.select(neg, nx, px)
    }

    /// `FPConvert` of `x` (this format) to `to`.
    pub fn convert(&self, b: &mut Builder, x: Value, to: &Vfp, m: Mode) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        fl.add(b, ux.snan, IOC);
        let frac = b.extract(x, 0, Width::new(self.f));
        let frac = b.zext(frac, W128);
        let pay = if to.f >= self.f {
            let k = k32(b, i64::from(to.f - self.f));
            shl(b, frac, k)
        } else {
            let k = k32(b, i64::from(self.f - to.f));
            shr(b, frac, k)
        };
        let pay = b.trunc(pay, to.width());
        let nanb = to.signed(b, ux.sign, to.inf_bits() | to.quiet_bit());
        let nan = b.or(nanb, pay);
        let dn = to.default_nan(b);
        let nan = b.select(m.dn, dn, nan);
        let one = k128(b, 1);
        let fin = b.or(ux.zero, ux.inf);
        let fin = b.or(fin, ux.nan);
        let sig = b.select(fin, one, ux.sig);
        let (packed, pf) = to.round_pack(b, ux.sign, ux.ex, sig, m);
        let ns = b.not(fin);
        let z32 = k32(b, 0);
        let pf = b.select(ns, pf, z32);
        fl.merge(b, pf);
        let inf = to.signed(b, ux.sign, to.inf_bits());
        let zero = to.signed(b, ux.sign, 0);
        let r = b.select(ux.zero, zero, packed);
        let r = b.select(ux.inf, inf, r);
        let r = b.select(ux.nan, nan, r);
        (r, fl.value(b))
    }

    /// `FixedToFP` with no fraction bits: the 32-bit integer `x` (signed
    /// when `signed`) rounded to this format by `m`.
    pub fn from_int(&self, b: &mut Builder, x: Value, signed: bool, m: Mode) -> (Value, Value) {
        let mut fl = Flags::new();
        let sign = if signed {
            b.extract(x, 31, Width::W1)
        } else {
            b.konst(Width::W1, 0)
        };
        let z32 = k32(b, 0);
        let negx = b.sub(z32, x);
        let mag = b.select(sign, negx, x);
        let mag = b.zext(mag, W128);
        let zero = is_zero(b, x);
        let one = k128(b, 1);
        let sig = b.select(zero, one, mag);
        let (packed, pf) = self.round_pack(b, sign, z32, sig, m);
        let nz = b.not(zero);
        let pf = b.select(nz, pf, z32);
        fl.merge(b, pf);
        let pz = self.k(b, 0);
        let r = b.select(zero, pz, packed);
        (r, fl.value(b))
    }

    /// `FPToFixed` with no fraction bits to a 32-bit integer (signed when
    /// `signed`), rounded by `m`: saturating, a NaN giving 0, both raising
    /// IOC.
    pub fn to_int(&self, b: &mut Builder, x: Value, signed: bool, m: Mode) -> (Value, Value) {
        self.to_fixed(b, x, signed, 0, 32, m)
    }

    /// `FixedToFP`: the `size`-bit fixed-point `x` (signed when `signed`)
    /// with `fbits` fraction bits rounded to this format by `m`.
    pub fn from_fixed(
        &self,
        b: &mut Builder,
        x: Value,
        signed: bool,
        fbits: u32,
        m: Mode,
    ) -> (Value, Value) {
        let mut fl = Flags::new();
        let x = if signed {
            b.sext(x, Width::W32)
        } else {
            b.zext(x, Width::W32)
        };
        let sign = if signed {
            b.extract(x, 31, Width::W1)
        } else {
            b.konst(Width::W1, 0)
        };
        let z32 = k32(b, 0);
        let negx = b.sub(z32, x);
        let mag = b.select(sign, negx, x);
        let mag = b.zext(mag, W128);
        let zero = is_zero(b, x);
        let one = k128(b, 1);
        let sig = b.select(zero, one, mag);
        let ex = k32(b, -i64::from(fbits));
        let (packed, pf) = self.round_pack(b, sign, ex, sig, m);
        let nz = b.not(zero);
        let pf = b.select(nz, pf, z32);
        fl.merge(b, pf);
        let pz = self.k(b, 0);
        let r = b.select(zero, pz, packed);
        (r, fl.value(b))
    }

    /// `FPToFixed` to a `size`-bit integer (16 or 32; signed when `signed`)
    /// with `fbits` fraction bits, rounded by `m`: saturating, a NaN giving
    /// 0, both raising IOC.
    pub fn to_fixed(
        &self,
        b: &mut Builder,
        x: Value,
        signed: bool,
        fbits: u32,
        size: u32,
        m: Mode,
    ) -> (Value, Value) {
        let mut fl = Flags::new();
        let ux = self.unpack(b, x, m, &mut fl);
        let z32 = k32(b, 0);
        let fb = k32(b, i64::from(fbits));
        let ex = b.add(ux.ex, fb);
        let neg_ex = b.cmp(CmpOp::Slt, ex, z32);
        let big_k = k32(b, 64);
        let huge = b.cmp(CmpOp::Slt, big_k, ex);
        let left = umin(b, ex, 64);
        let left = b.select(neg_ex, z32, left);
        let whole_l = shl(b, ux.sig, left);
        let n = b.sub(z32, ex);
        let n = b.select(neg_ex, n, z32);
        let n = umin(b, n, 129);
        let whole_r = shr(b, ux.sig, n);
        let one = k32(b, 1);
        let gp = b.sub(n, one);
        let gword = shr(b, ux.sig, gp);
        let g = b.trunc(gword, Width::W1);
        let one128 = k128(b, 1);
        let gm = shl(b, one128, gp);
        let low = b.sub(gm, one128);
        let rest = b.and(ux.sig, low);
        let rest = nonzero(b, rest);
        let zero1 = b.konst(Width::W1, 0);
        let g = b.select(neg_ex, g, zero1);
        let rest = b.select(neg_ex, rest, zero1);
        let whole = b.select(neg_ex, whole_r, whole_l);
        let lsb = b.trunc(whole, Width::W1);
        let inc = round_up(b, m, ux.sign, lsb, g, rest);
        let inc = b.zext(inc, W128);
        let mag = b.add(whole, inc);
        let inexact = b.or(g, rest);
        let (pos_max, neg_max): (u128, u128) = if signed {
            ((1 << (size - 1)) - 1, 1 << (size - 1))
        } else {
            ((1 << size) - 1, 0)
        };
        let pmax = k128(b, pos_max);
        let nmax = k128(b, neg_max);
        let lim = b.select(ux.sign, nmax, pmax);
        let over = b.cmp(CmpOp::Ult, lim, mag);
        let over = b.or(over, huge);
        let over = b.or(over, ux.inf);
        let ws = Width::new(size);
        let low = b.trunc(mag, ws);
        let zs = b.konst(ws, 0);
        let negm = b.sub(zs, low);
        let val = b.select(ux.sign, negm, low);
        let spk = b.konst(ws, pos_max);
        let snk = b.konst(ws, neg_max);
        let sat = b.select(ux.sign, snk, spk);
        let r = b.select(over, sat, val);
        let r = b.select(ux.zero, zs, r);
        let r = b.select(ux.nan, zs, r);
        let ioc = b.or(over, ux.nan);
        let nz = b.not(ux.zero);
        let ioc = b.and(ioc, nz);
        fl.add(b, ioc, IOC);
        let nioc = b.not(ioc);
        let ixc = b.and(inexact, nioc);
        let ixc = b.and(ixc, nz);
        fl.add(b, ixc, IXC);
        (r, fl.value(b))
    }
}
