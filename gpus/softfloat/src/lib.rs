#![no_std]

const NO_EXP: u32 = -100_000i32 as u32;
const LOGICAL_EQUAL: u16 = 164;

/// The integer/boolean subset of SPIR-V used by the finite emitter.
pub trait Builder {
    fn u32t(&mut self) -> u32;
    fn i32t(&mut self) -> u32;
    fn u64t(&mut self) -> u32;
    fn boolt(&mut self) -> u32;
    fn c_u32(&mut self, value: u32) -> u32;
    fn c_i32(&mut self, value: i32) -> u32;
    fn c_u64(&mut self, value: u64) -> u32;
    fn c_bool(&mut self, value: bool) -> u32;
    fn emit(&mut self, opcode: u16, ty: u32, operands: &[u32]) -> u32;
    fn ext(&mut self, ty: u32, opcode: u32, operands: &[u32]) -> u32;
}

pub struct FiniteFma {
    pub bits: u32,
    pub product_sign: u32,
    pub addend_sign: u32,
    pub a_zero: u32,
    pub b_zero: u32,
}

/// Emit the finite binary64 fused operation. Operands and results are SSA IDs.
/// Rounding modes 0, 1, 2 and 3 are nearest-even, down, up and toward zero.
/// The caller handles nonfinite operands and its guest's denormal controls.
pub fn fma64_finite(builder: &mut impl Builder, a: u32, b: u32, c: u32, mode: u32) -> FiniteFma {
    fma64_finite_with_ftz(builder, a, b, c, mode, false)
}

pub fn fma64_finite_with_ftz(
    builder: &mut impl Builder,
    a: u32,
    b: u32,
    c: u32,
    mode: u32,
    flush_before_rounding: bool,
) -> FiniteFma {
    Emitter(builder).fma(a, b, c, mode, flush_before_rounding)
}

struct Emitter<'a, B>(&'a mut B);

impl<B: Builder> Emitter<'_, B> {
    fn halves64(&mut self, v: u32) -> (u32, u32) {
        let u = self.0.u32t();
        let t = self.0.u64t();
        let lo = self.0.emit(op::U_CONVERT, u, &[v]);
        let k = self.0.c_u32(32);
        let h = self.0.emit(op::SHIFT_RIGHT_LOGICAL, t, &[v, k]);
        let hi = self.0.emit(op::U_CONVERT, u, &[h]);
        (lo, hi)
    }

    fn q(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let t = self.0.u64t();
        self.0.emit(opc, t, &[a, b])
    }

    fn qk(&mut self, opc: u16, a: u32, k: u64) -> u32 {
        let kk = self.0.c_u64(k);
        self.q(opc, a, kk)
    }

    fn qs(&mut self, opc: u16, a: u32, n: u32) -> u32 {
        let t = self.0.u64t();
        self.0.emit(opc, t, &[a, n])
    }

    fn qsk(&mut self, opc: u16, a: u32, n: u32) -> u32 {
        let k = self.0.c_u32(n);
        self.qs(opc, a, k)
    }

    fn qb(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let t = self.0.boolt();
        self.0.emit(opc, t, &[a, b])
    }

    fn qbk(&mut self, opc: u16, a: u32, k: u64) -> u32 {
        let kk = self.0.c_u64(k);
        self.qb(opc, a, kk)
    }

    fn qsel(&mut self, p: u32, a: u32, b: u32) -> u32 {
        let t = self.0.u64t();
        self.select(t, p, a, b)
    }

    fn usel(&mut self, p: u32, a: u32, b: u32) -> u32 {
        let u = self.0.u32t();
        self.select(u, p, a, b)
    }

    fn zero64(&mut self, x: u32) -> u32 {
        let m = self.qk(op::BITWISE_AND, x, !(1 << 63));
        self.qbk(op::I_EQUAL, m, 0)
    }

    fn lor_sel(&mut self, p: u32, a: u32, b: u32) -> u32 {
        let t = self.0.boolt();
        self.select(t, p, a, b)
    }

    fn overflow_to_inf(&mut self, neg: u32, mode: u32) -> u32 {
        match mode {
            0 => self.0.c_bool(true),
            1 => neg,
            2 => self.lnot(neg),
            _ => self.0.c_bool(false),
        }
    }

    fn msb64(&mut self, x: u32) -> u32 {
        let u = self.0.u32t();
        let i = self.0.i32t();
        let (lo, hi) = self.halves64(x);
        let mh = self.0.ext(i, glsl::FIND_U_MSB, &[hi]);
        let ml = self.0.ext(i, glsl::FIND_U_MSB, &[lo]);
        let k32 = self.0.c_u32(32);
        let mh = self.0.emit(op::BITCAST, u, &[mh]);
        let ml = self.0.emit(op::BITCAST, u, &[ml]);
        let mh = self.0.emit(op::I_ADD, u, &[mh, k32]);
        let hz = self.cmp_k(op::I_EQUAL, hi, 0);
        self.usel(hz, ml, mh)
    }

    /// Sign (bool), unbiased exponent of the significand's last bit (i32 in
    /// a u32, `NO_EXP` for zero) and 53-bit significand of a finite double.
    fn parts64(&mut self, x: u32) -> (u32, u32, u32) {
        let u = self.0.u32t();
        let s = self.qbk(op::U_GREATER_THAN_EQUAL, x, 1 << 63);
        let mag = self.qk(op::BITWISE_AND, x, !(1 << 63));
        let e = self.qsk(op::SHIFT_RIGHT_LOGICAL, mag, 52);
        let e = self.0.emit(op::U_CONVERT, u, &[e]);
        let f = self.qk(op::BITWISE_AND, x, (1 << 52) - 1);
        let e0 = self.cmp_k(op::I_EQUAL, e, 0);
        let im = self.qk(op::BITWISE_OR, f, 1 << 52);
        let sig = self.qsel(e0, f, im);
        let k1 = self.0.c_u32(1);
        let ee = self.usel(e0, k1, e);
        let k = self.0.c_u32(1075);
        let ex = self.0.emit(op::I_SUB, u, &[ee, k]);
        let z = self.zero64(x);
        let none = self.0.c_u32(NO_EXP);
        (s, self.usel(z, none, ex), sig)
    }

    fn fma(&mut self, a: u32, b: u32, c: u32, mode: u32, flush_before_rounding: bool) -> FiniteFma {
        let u = self.0.u32t();
        let (sa, ea, ma) = self.parts64(a);
        let (sb, eb, mb) = self.parts64(b);
        let (sc, ec, mc) = self.parts64(c);
        let sp = {
            let t = self.0.boolt();
            self.0.emit(op::LOGICAL_NOT_EQUAL, t, &[sa, sb])
        };
        let za = self.zero64(a);
        let zb = self.zero64(b);
        let pz = self.lor(za, zb);
        let ep = self.0.emit(op::I_ADD, u, &[ea, eb]);
        let none = self.0.c_u32(NO_EXP);
        let ep = self.usel(pz, none, ep);
        let (ph, pl) = self.mul53(ma, mb);
        let z64 = self.0.c_u64(0);
        let ph = self.qsel(pz, z64, ph);
        let pl = self.qsel(pz, z64, pl);
        let (ph, pl, ep) = self.norm128(ph, pl, ep);
        let (ch, cl, ec) = self.norm128(z64, mc, ec);
        let pbig = {
            let gt = self.qb(op::S_GREATER_THAN, ep, ec);
            let eq = self.qb(op::I_EQUAL, ep, ec);
            let hgt = self.qb(op::U_GREATER_THAN, ph, ch);
            let heq = self.qb(op::I_EQUAL, ph, ch);
            let lge = self.qb(op::U_GREATER_THAN_EQUAL, pl, cl);
            let tie = self.land(heq, lge);
            let mge = self.lor(hgt, tie);
            let e_mge = self.land(eq, mge);
            self.lor(gt, e_mge)
        };
        let xh = self.qsel(pbig, ph, ch);
        let xl = self.qsel(pbig, pl, cl);
        let yh = self.qsel(pbig, ch, ph);
        let yl = self.qsel(pbig, cl, pl);
        let ex = self.usel(pbig, ep, ec);
        let ey = self.usel(pbig, ec, ep);
        let sx = self.lor_sel(pbig, sp, sc);
        let d = self.0.emit(op::I_SUB, u, &[ex, ey]);
        let (yh, yl) = self.shr_jam128(yh, yl, d);
        let same = {
            let t = self.0.boolt();
            self.0.emit(LOGICAL_EQUAL, t, &[sp, sc])
        };
        let (ah, al) = self.add128(xh, xl, yh, yl);
        let (dh, dl) = self.sub128(xh, xl, yh, yl);
        let sh = self.qsel(same, ah, dh);
        let sl = self.qsel(same, al, dl);
        let sum_zero = {
            let o = self.q(op::BITWISE_OR, sh, sl);
            self.qbk(op::I_EQUAL, o, 0)
        };
        let r = self.round128((sh, sl), ex, sx, mode, flush_before_rounding);
        let sbit = self.0.c_u64(1 << 63);
        let rs = self.q(op::BITWISE_OR, r, sbit);
        let r = self.qsel(sx, rs, r);
        let zc = self.zero64(c);
        let both_zero = self.land(pz, zc);
        let zsign = if mode == 1 {
            self.lor(sp, sc)
        } else {
            self.land(sp, sc)
        };
        let exact_sign = self.0.c_bool(mode == 1);
        let zs = self.lor_sel(both_zero, zsign, exact_sign);
        let zr = self.qsel(zs, sbit, z64);
        let r = self.qsel(sum_zero, zr, r);
        FiniteFma {
            bits: r,
            product_sign: sp,
            addend_sign: sc,
            a_zero: za,
            b_zero: zb,
        }
    }

    /// The 106-bit product of two 53-bit significands as `(hi, lo)`.
    fn mul53(&mut self, a: u32, b: u32) -> (u32, u32) {
        let m32 = 0xffff_ffffu64;
        let al = self.qk(op::BITWISE_AND, a, m32);
        let ah = self.qsk(op::SHIFT_RIGHT_LOGICAL, a, 32);
        let bl = self.qk(op::BITWISE_AND, b, m32);
        let bh = self.qsk(op::SHIFT_RIGHT_LOGICAL, b, 32);
        let ll = self.q(op::I_MUL, al, bl);
        let lh = self.q(op::I_MUL, al, bh);
        let hl = self.q(op::I_MUL, ah, bl);
        let hh = self.q(op::I_MUL, ah, bh);
        let mid = self.q(op::I_ADD, lh, hl);
        let mid_lo = self.qsk(op::SHIFT_LEFT_LOGICAL, mid, 32);
        let lo = self.q(op::I_ADD, ll, mid_lo);
        let carry = {
            let c = self.qb(op::U_LESS_THAN, lo, ll);
            let one = self.0.c_u64(1);
            let z = self.0.c_u64(0);
            self.qsel(c, one, z)
        };
        let mid_hi = self.qsk(op::SHIFT_RIGHT_LOGICAL, mid, 32);
        let hi = self.q(op::I_ADD, hh, mid_hi);
        let hi = self.q(op::I_ADD, hi, carry);
        (hi, lo)
    }

    /// Shifts a 128-bit value so that its top bit is bit 125, adjusting the
    /// exponent of its last bit; zero is left alone.
    fn norm128(&mut self, h: u32, l: u32, e: u32) -> (u32, u32, u32) {
        let u = self.0.u32t();
        let hz = self.qbk(op::I_EQUAL, h, 0);
        let mh = self.msb64(h);
        let ml = self.msb64(l);
        let k64 = self.0.c_u32(64);
        let mh64 = self.0.emit(op::I_ADD, u, &[mh, k64]);
        let msb = self.usel(hz, ml, mh64);
        let k125 = self.0.c_u32(125);
        let s = self.0.emit(op::I_SUB, u, &[k125, msb]);
        let o = self.q(op::BITWISE_OR, h, l);
        let zero = self.qbk(op::I_EQUAL, o, 0);
        let z = self.0.c_u32(0);
        let s = self.usel(zero, z, s);
        let (nh, nl) = self.shl128(h, l, s);
        let ne = self.0.emit(op::I_SUB, u, &[e, s]);
        (nh, nl, ne)
    }

    /// `(h, l) << n` for `n` from 0 to 128.
    fn shl128(&mut self, h: u32, l: u32, n: u32) -> (u32, u32) {
        let u = self.0.u32t();
        let k63 = self.0.c_u32(63);
        let k64 = self.0.c_u32(64);
        let z = self.0.c_u32(0);
        let z64 = self.0.c_u64(0);
        let big = self.qb(op::U_GREATER_THAN_EQUAL, n, k64);
        let n1 = self.0.emit(op::BITWISE_AND, u, &[n, k63]);
        let inv = self.0.emit(op::I_SUB, u, &[k64, n1]);
        let inv = self.0.ext(u, glsl::U_MIN, &[inv, k63]);
        let nz = self.qb(op::I_EQUAL, n1, z);
        let carry = self.qs(op::SHIFT_RIGHT_LOGICAL, l, inv);
        let carry = self.qsel(nz, z64, carry);
        let hs = self.qs(op::SHIFT_LEFT_LOGICAL, h, n1);
        let hs = self.q(op::BITWISE_OR, hs, carry);
        let ls = self.qs(op::SHIFT_LEFT_LOGICAL, l, n1);
        let rh = self.qsel(big, ls, hs);
        let rl = self.qsel(big, z64, ls);
        let k128 = self.0.c_u32(128);
        let all = self.qb(op::U_GREATER_THAN_EQUAL, n, k128);
        (self.qsel(all, z64, rh), rl)
    }

    /// `(h, l) >> n` for any `n` (a negative `n` meaning a huge shift), the
    /// bits shifted out ORed into bit 0.
    fn shr_jam128(&mut self, h: u32, l: u32, n: u32) -> (u32, u32) {
        let u = self.0.u32t();
        let k63 = self.0.c_u32(63);
        let k64 = self.0.c_u32(64);
        let k128 = self.0.c_u32(128);
        let z = self.0.c_u32(0);
        let z64 = self.0.c_u64(0);
        let huge = self.qb(op::U_GREATER_THAN_EQUAL, n, k128);
        let big = self.qb(op::U_GREATER_THAN_EQUAL, n, k64);
        let n1 = self.0.emit(op::BITWISE_AND, u, &[n, k63]);
        let inv = self.0.emit(op::I_SUB, u, &[k64, n1]);
        let inv = self.0.ext(u, glsl::U_MIN, &[inv, k63]);
        let nz = self.qb(op::I_EQUAL, n1, z);
        let carry = self.qs(op::SHIFT_LEFT_LOGICAL, h, inv);
        let carry = self.qsel(nz, z64, carry);
        let ls = self.qs(op::SHIFT_RIGHT_LOGICAL, l, n1);
        let ls = self.q(op::BITWISE_OR, ls, carry);
        let hs = self.qs(op::SHIFT_RIGHT_LOGICAL, h, n1);
        let lost_small = self.qs(op::SHIFT_LEFT_LOGICAL, l, inv);
        let lost_small = self.qsel(nz, z64, lost_small);
        let lost_big = {
            let m = self.qs(op::SHIFT_LEFT_LOGICAL, h, inv);
            let m = self.qsel(nz, z64, m);
            self.q(op::BITWISE_OR, m, l)
        };
        let rh = self.qsel(big, z64, hs);
        let rl = self.qsel(big, hs, ls);
        let lost = self.qsel(big, lost_big, lost_small);
        let all = self.q(op::BITWISE_OR, h, l);
        let rh = self.qsel(huge, z64, rh);
        let rl = self.qsel(huge, z64, rl);
        let lost = self.qsel(huge, all, lost);
        let sticky = self.qbk(op::I_NOT_EQUAL, lost, 0);
        let one = self.0.c_u64(1);
        let sb = self.qsel(sticky, one, z64);
        (rh, self.q(op::BITWISE_OR, rl, sb))
    }

    fn add128(&mut self, ah: u32, al: u32, bh: u32, bl: u32) -> (u32, u32) {
        let l = self.q(op::I_ADD, al, bl);
        let c = self.qb(op::U_LESS_THAN, l, al);
        let one = self.0.c_u64(1);
        let z = self.0.c_u64(0);
        let cy = self.qsel(c, one, z);
        let h = self.q(op::I_ADD, ah, bh);
        (self.q(op::I_ADD, h, cy), l)
    }

    fn sub128(&mut self, ah: u32, al: u32, bh: u32, bl: u32) -> (u32, u32) {
        let l = self.q(op::I_SUB, al, bl);
        let c = self.qb(op::U_LESS_THAN, al, bl);
        let one = self.0.c_u64(1);
        let z = self.0.c_u64(0);
        let bw = self.qsel(c, one, z);
        let h = self.q(op::I_SUB, ah, bh);
        (self.q(op::I_SUB, h, bw), l)
    }

    /// Rounds a nonzero 128-bit magnitude times `2^e` to F64 magnitude bits.
    fn round128(
        &mut self,
        (h, l): (u32, u32),
        e: u32,
        neg: u32,
        mode: u32,
        flush_before_rounding: bool,
    ) -> u32 {
        let u = self.0.u32t();
        let hz = self.qbk(op::I_EQUAL, h, 0);
        let mh = self.msb64(h);
        let ml = self.msb64(l);
        let k64 = self.0.c_u32(64);
        let mh64 = self.0.emit(op::I_ADD, u, &[mh, k64]);
        let msb = self.usel(hz, ml, mh64);
        let k52 = self.0.c_u32(52);
        let drop_n = self.0.emit(op::I_SUB, u, &[msb, k52]);
        let m1074 = self.0.c_i32(-1074);
        let drop_d = self.0.emit(op::I_SUB, u, &[m1074, e]);
        let drop = self.0.ext(u, glsl::S_MAX, &[drop_n, drop_d]);
        let z = self.0.c_u32(0);
        let pos = self.qb(op::S_GREATER_THAN, drop, z);
        let k128 = self.0.c_u32(128);
        let n = self.0.ext(u, glsl::U_MIN, &[drop, k128]);
        let n = self.usel(pos, n, z);
        let (_, ql) = self.shr128(h, l, n);
        let (mh, ml) = self.mask128(n);
        let rh = self.q(op::BITWISE_AND, h, mh);
        let rl = self.q(op::BITWISE_AND, l, ml);
        let (hh, hl) = self.half128(n);
        let gt = {
            let gt_h = self.qb(op::U_GREATER_THAN, rh, hh);
            let eq_h = self.qb(op::I_EQUAL, rh, hh);
            let gt_l = self.qb(op::U_GREATER_THAN, rl, hl);
            let lo = self.land(eq_h, gt_l);
            self.lor(gt_h, lo)
        };
        let eq = {
            let eq_h = self.qb(op::I_EQUAL, rh, hh);
            let eq_l = self.qb(op::I_EQUAL, rl, hl);
            self.land(eq_h, eq_l)
        };
        let lost = {
            let o = self.q(op::BITWISE_OR, rh, rl);
            self.qbk(op::I_NOT_EQUAL, o, 0)
        };
        let inc = match mode {
            0 => {
                let odd = self.qk(op::BITWISE_AND, ql, 1);
                let oddb = self.qbk(op::I_NOT_EQUAL, odd, 0);
                let tie = self.land(eq, oddb);
                self.lor(gt, tie)
            }
            1 => self.land(lost, neg),
            2 => {
                let p = self.lnot(neg);
                self.land(lost, p)
            }
            _ => self.0.c_bool(false),
        };
        let one = self.0.c_u64(1);
        let z64 = self.0.c_u64(0);
        let incv = self.qsel(inc, one, z64);
        let left = {
            let nd = self.0.emit(op::S_NEGATE, u, &[drop]);
            let k63 = self.0.c_u32(63);
            let nd = self.0.ext(u, glsl::U_MIN, &[nd, k63]);
            let nd = self.usel(pos, z, nd);
            self.qs(op::SHIFT_LEFT_LOGICAL, l, nd)
        };
        let q = self.qsel(pos, ql, left);
        let q = self.q(op::I_ADD, q, incv);
        let field = {
            let k = self.0.c_u32(1074);
            let t = self.0.emit(op::I_ADD, u, &[e, drop]);
            self.0.emit(op::I_ADD, u, &[t, k])
        };
        let k2047 = self.0.c_u32(2047);
        let big = self.qb(op::S_GREATER_THAN_EQUAL, field, k2047);
        let field = self.0.ext(u, glsl::U_MIN, &[field, k2047]);
        let t = self.0.u64t();
        let fv = self.0.emit(op::U_CONVERT, t, &[field]);
        let fv = self.qsk(op::SHIFT_LEFT_LOGICAL, fv, 52);
        let r = self.q(op::I_ADD, fv, q);
        let over = self.qbk(op::U_GREATER_THAN_EQUAL, r, 0x7ff0_0000_0000_0000);
        let over = self.lor(over, big);
        let up = self.overflow_to_inf(neg, mode);
        let inf = self.0.c_u64(0x7ff0_0000_0000_0000);
        let maxf = self.0.c_u64(0x7fef_ffff_ffff_ffff);
        let ov = self.qsel(up, inf, maxf);
        let rounded = self.qsel(over, ov, r);
        if flush_before_rounding {
            let exact_exponent = self.0.emit(op::I_ADD, u, &[msb, e]);
            let min_normal_exponent = self.0.c_i32(-1022);
            let tiny = self.qb(op::S_GREATER_THAN, min_normal_exponent, exact_exponent);
            self.qsel(tiny, z64, rounded)
        } else {
            rounded
        }
    }

    /// `(h, l) >> n` for `n` from 0 to 128.
    fn shr128(&mut self, h: u32, l: u32, n: u32) -> (u32, u32) {
        let u = self.0.u32t();
        let k63 = self.0.c_u32(63);
        let k64 = self.0.c_u32(64);
        let z = self.0.c_u32(0);
        let z64 = self.0.c_u64(0);
        let big = self.qb(op::U_GREATER_THAN_EQUAL, n, k64);
        let n1 = self.0.emit(op::BITWISE_AND, u, &[n, k63]);
        let inv = self.0.emit(op::I_SUB, u, &[k64, n1]);
        let inv = self.0.ext(u, glsl::U_MIN, &[inv, k63]);
        let nz = self.qb(op::I_EQUAL, n1, z);
        let carry = self.qs(op::SHIFT_LEFT_LOGICAL, h, inv);
        let carry = self.qsel(nz, z64, carry);
        let ls = self.qs(op::SHIFT_RIGHT_LOGICAL, l, n1);
        let ls = self.q(op::BITWISE_OR, ls, carry);
        let hs = self.qs(op::SHIFT_RIGHT_LOGICAL, h, n1);
        let k128 = self.0.c_u32(128);
        let all = self.qb(op::U_GREATER_THAN_EQUAL, n, k128);
        let rl = self.qsel(big, hs, ls);
        (self.qsel(big, z64, hs), self.qsel(all, z64, rl))
    }

    /// `2^n - 1` as `(hi, lo)`, `n` from 0 to 128.
    fn mask128(&mut self, n: u32) -> (u32, u32) {
        let one = self.0.c_u64(1);
        let z = self.0.c_u64(0);
        let (ph, pl) = self.shl128(z, one, n);
        self.sub128(ph, pl, z, one)
    }

    /// `2^(n-1)` as `(hi, lo)` (0 for `n` = 0), `n` from 0 to 128.
    fn half128(&mut self, n: u32) -> (u32, u32) {
        let u = self.0.u32t();
        let one = self.0.c_u64(1);
        let z = self.0.c_u64(0);
        let k1 = self.0.c_u32(1);
        let nz = {
            let zz = self.0.c_u32(0);
            self.qb(op::I_EQUAL, n, zz)
        };
        let nm1 = self.0.emit(op::I_SUB, u, &[n, k1]);
        let zz = self.0.c_u32(0);
        let nm1 = self.usel(nz, zz, nm1);
        let (h, l) = self.shl128(z, one, nm1);
        (self.qsel(nz, z, h), self.qsel(nz, z, l))
    }

    fn select(&mut self, ty: u32, cond: u32, a: u32, b: u32) -> u32 {
        self.0.emit(op::SELECT, ty, &[cond, a, b])
    }

    fn cmp_k(&mut self, opc: u16, a: u32, k: u32) -> u32 {
        let k = self.0.c_u32(k);
        self.qb(opc, a, k)
    }

    fn lnot(&mut self, a: u32) -> u32 {
        let t = self.0.boolt();
        self.0.emit(op::LOGICAL_NOT, t, &[a])
    }

    fn land(&mut self, a: u32, b: u32) -> u32 {
        self.qb(op::LOGICAL_AND, a, b)
    }

    fn lor(&mut self, a: u32, b: u32) -> u32 {
        self.qb(op::LOGICAL_OR, a, b)
    }
}

mod op {
    pub(super) const BITCAST: u16 = 124;
    pub(super) const BITWISE_AND: u16 = 199;
    pub(super) const BITWISE_OR: u16 = 197;
    pub(super) const I_ADD: u16 = 128;
    pub(super) const I_EQUAL: u16 = 170;
    pub(super) const I_MUL: u16 = 132;
    pub(super) const I_NOT_EQUAL: u16 = 171;
    pub(super) const I_SUB: u16 = 130;
    pub(super) const LOGICAL_AND: u16 = 167;
    pub(super) const LOGICAL_NOT: u16 = 168;
    pub(super) const LOGICAL_NOT_EQUAL: u16 = 165;
    pub(super) const LOGICAL_OR: u16 = 166;
    pub(super) const SELECT: u16 = 169;
    pub(super) const SHIFT_LEFT_LOGICAL: u16 = 196;
    pub(super) const SHIFT_RIGHT_LOGICAL: u16 = 194;
    pub(super) const S_GREATER_THAN: u16 = 173;
    pub(super) const S_GREATER_THAN_EQUAL: u16 = 175;
    pub(super) const S_NEGATE: u16 = 126;
    pub(super) const U_CONVERT: u16 = 113;
    pub(super) const U_GREATER_THAN: u16 = 172;
    pub(super) const U_GREATER_THAN_EQUAL: u16 = 174;
    pub(super) const U_LESS_THAN: u16 = 176;
}

mod glsl {
    pub(super) const FIND_U_MSB: u32 = 75;
    pub(super) const S_MAX: u32 = 42;
    pub(super) const U_MIN: u32 = 38;
}
