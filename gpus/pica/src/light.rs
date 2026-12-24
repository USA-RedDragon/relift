//! Fragment lighting: the code-shaping part of `regs::Lighting`
//! ([`LightConfig`]), its data words, and the lighting equations written
//! once over an arithmetic ([`Ar`]) that is either f32 in Rust (for
//! `frag::eval`) or SPIR-V instructions (in `frag`), so both forms run the
//! same operations in the same order.
//!
//! The rules (documented or assumed) are in README.md ("Fragment
//! lighting"). Arithmetic is f32 throughout; the two colours leave as
//! 8-bit values (`round(clamp(x, 0, 1) 255)`).

use crate::f24;
use crate::regs::Lighting;

/// Table slots of `GPUREG_LIGHTING_LUTINPUT_*` (and bit numbers of
/// [`LightConfig::luts`]).
pub mod slot {
    pub const D0: usize = 0;
    pub const D1: usize = 1;
    pub const SP: usize = 2;
    pub const FR: usize = 3;
    pub const RB: usize = 4;
    pub const RG: usize = 5;
    pub const RR: usize = 6;
}

/// LUT inputs (`GPUREG_LIGHTING_LUTINPUT_SELECT`).
pub mod input {
    pub const NH: u8 = 0;
    pub const VH: u8 = 1;
    pub const NV: u8 = 2;
    pub const LN: u8 = 3;
    pub const SP: u8 = 4;
    pub const CP: u8 = 5;
}

/// The tables (D0, D1, SP, FR, RB, RG, RR) light environment `env`
/// (CONFIG0 bits 4-7) makes available, as a mask over [`slot`]; `None` for
/// the values 3dbrew does not list.
pub fn available(env: u8) -> Option<u8> {
    Some(match env {
        0 => 0x45,
        1 => 0x4c,
        2 => 0x43,
        3 => 0x0b,
        4 => 0x77,
        5 => 0x7d,
        6 => 0x4f,
        8 => 0x7f,
        _ => return None,
    })
}

/// One light slot (the n-th entry of the permutation).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Slot {
    pub directional: bool,
    pub two_sided: bool,
    pub geo0: bool,
    pub geo1: bool,
    /// Spot table used (CONFIG1 bit 8 + id clear and SP available).
    pub spot: bool,
    /// Distance attenuation used (CONFIG1 bit 24 + id clear).
    pub atten: bool,
    /// Shadow applies to this light (CONFIG1 bit id clear).
    pub shadow: bool,
}

/// What the lighting code depends on.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct LightConfig {
    /// Active lights, 1..=8.
    pub num: u8,
    pub slots: [Slot; 8],
    /// CONFIG0 bits 4-7.
    pub env: u8,
    /// 0 none, 1 primary alpha, 2 secondary alpha, 3 both.
    pub fresnel: u8,
    /// Bit k: table slot k reads its table (available in `env` and, but
    /// for SP, its CONFIG1 disable bit clear).
    pub luts: u8,
    pub input: [u8; 7],
    /// Bit k: slot k's input is used as is (`LUTINPUT_ABS` bit set).
    pub raw: u8,
    pub scale: [u8; 7],
    pub clamp_highlights: bool,
    /// 0 none, 1 bump map, 2 tangent map.
    pub bump_mode: u8,
    pub bump_unit: u8,
    /// Recompute the z of the perturbation vector (CONFIG0 bit 30 clear).
    pub bump_renorm: bool,
    pub shadow: bool,
    pub shadow_primary: bool,
    pub shadow_secondary: bool,
    pub shadow_invert: bool,
    pub shadow_alpha: bool,
    pub shadow_unit: u8,
}

impl LightConfig {
    pub fn of(l: &Lighting) -> LightConfig {
        let c0 = l.config0;
        let c1 = l.config1;
        let env = l.environment();
        let avail = available(env).unwrap_or(0);
        let num = l.num_lights.clamp(1, 8);
        let mut slots = [Slot::default(); 8];
        for (k, s) in slots.iter_mut().enumerate().take(usize::from(num)) {
            let id = usize::from(l.permutation[k] & 7);
            let lt = &l.lights[id];
            *s = Slot {
                directional: lt.directional,
                two_sided: lt.two_sided,
                geo0: lt.geometric0,
                geo1: lt.geometric1,
                spot: avail >> slot::SP & 1 != 0 && c1 >> (8 + id) & 1 == 0,
                atten: c1 >> (24 + id) & 1 == 0,
                shadow: c1 >> id & 1 == 0,
            };
        }
        let mut luts = avail & 1 << slot::SP;
        for (k, n) in [(slot::D0, 0), (slot::D1, 1), (3, 3), (4, 4), (5, 5), (6, 6)] {
            if avail >> k & 1 != 0 && l.lut_enabled(n) {
                luts |= 1 << k;
            }
        }
        let mut raw = 0;
        for k in 0..7 {
            if l.lut_input_raw(k) {
                raw |= 1 << k;
            }
        }
        LightConfig {
            num,
            slots,
            env,
            fresnel: l.fresnel(),
            luts,
            input: core::array::from_fn(|k| l.lut_input(k as u32)),
            raw,
            scale: core::array::from_fn(|k| l.lut_scale(k as u32)),
            clamp_highlights: c0 >> 27 & 1 != 0,
            bump_mode: (c0 >> 28 & 3) as u8,
            bump_unit: (c0 >> 22 & 3) as u8,
            bump_renorm: c0 >> 30 & 1 == 0,
            shadow: c0 & 1 != 0,
            shadow_primary: c0 >> 16 & 1 != 0,
            shadow_secondary: c0 >> 17 & 1 != 0,
            shadow_invert: c0 >> 18 & 1 != 0,
            shadow_alpha: c0 >> 19 & 1 != 0,
            shadow_unit: (c0 >> 24 & 3) as u8,
        }
    }

    /// A canonical word encoding.
    pub fn words(&self) -> Vec<u32> {
        let b = |v: bool, n: u32| u32::from(v) << n;
        let mut w = vec![
            u32::from(self.num)
                | u32::from(self.env) << 4
                | u32::from(self.fresnel) << 8
                | u32::from(self.luts) << 12
                | u32::from(self.raw) << 20,
            self.input
                .iter()
                .enumerate()
                .fold(0, |a, (k, &v)| a | u32::from(v) << (4 * k)),
            self.scale
                .iter()
                .enumerate()
                .fold(0, |a, (k, &v)| a | u32::from(v) << (4 * k)),
            b(self.clamp_highlights, 0)
                | u32::from(self.bump_mode) << 1
                | u32::from(self.bump_unit) << 3
                | b(self.bump_renorm, 5)
                | b(self.shadow, 6)
                | b(self.shadow_primary, 7)
                | b(self.shadow_secondary, 8)
                | b(self.shadow_invert, 9)
                | b(self.shadow_alpha, 10)
                | u32::from(self.shadow_unit) << 11,
        ];
        w.push(self.slots.iter().enumerate().fold(0, |a, (k, s)| {
            let v = b(s.directional, 0)
                | b(s.two_sided, 1)
                | b(s.geo0, 2)
                | b(s.geo1, 3)
                | b(s.spot, 4)
                | b(s.atten, 5)
                | b(s.shadow, 6);
            a | v << (8 * (k % 4))
        }));
        w
    }

    fn lut_on(&self, k: usize) -> bool {
        self.luts >> k & 1 != 0
    }
}

/// The lighting data elements (`uvec4`) after the combiner data: the
/// scene ambient (r, g, b), then per slot [`LIGHT_STRIDE`] elements:
/// specular0, specular1, diffuse, ambient (8-bit r, g, b), the position
/// (f32 bits x, y, z), the spot vector as stored (the negated direction,
/// f32), and (distance attenuation bias, scale) as f32.
pub const LIGHT_AMBIENT: u32 = 41;
pub const LIGHTS: u32 = 42;
pub const LIGHT_STRIDE: u32 = 7;
pub const LIGHT_DATA_END: u32 = LIGHTS + 8 * LIGHT_STRIDE;
/// The tables in order: D0, D1, (2 unused), FR, RB, RG, RR, (7 unused),
/// SP of slots 0-7, DA of slots 0-7 (slot order, not light id), 256
/// entries each, four to an element.
pub const LUT_LEN: u32 = 24 * 64;

/// A float1.5.10 value (IEEE half precision).
pub fn half(v: u16) -> f32 {
    let s = if v >> 15 != 0 { -1.0f32 } else { 1.0 };
    let e = i32::from(v >> 10 & 31);
    let m = f32::from(v & 0x3ff);
    match e {
        0 => s * m * 2f32.powi(-24),
        31 if m == 0.0 => s * f32::INFINITY,
        31 => f32::NAN,
        _ => s * (1.0 + m / 1024.0) * 2f32.powi(e - 15),
    }
}

/// A float1.7.12 value (the f24 layout with a 12-bit mantissa).
pub fn f20(v: u32) -> f32 {
    let v = v & 0xf_ffff;
    let b = (v >> 19) << 23 | (v >> 12 & 0x7f) << 16 | (v & 0xfff) << 4;
    f32::from_bits(f24::to_f32(b))
}

/// A fixed1.1.11 value (13-bit two's complement over 2048).
pub fn fix13(v: u16) -> f32 {
    f32::from(((v << 3) as i16) >> 3) / 2048.0
}

/// Writes the lighting data of `l` into `d` (the `frag::data` words).
pub fn put_data(l: &Lighting, d: &mut [u32], lut_base: u32) {
    let mut put = |e: u32, c: usize, v: u32| d[4 * e as usize + c] = v;
    for (k, &v) in l.ambient.iter().enumerate() {
        put(LIGHT_AMBIENT, k, u32::from(v));
    }
    let num = usize::from(l.num_lights.clamp(1, 8));
    let ids: Vec<usize> = (0..num)
        .map(|k| usize::from(l.permutation[k] & 7))
        .collect();
    for (k, &id) in ids.iter().enumerate() {
        let lt = &l.lights[id];
        let e = LIGHTS + LIGHT_STRIDE * k as u32;
        for (n, col) in [lt.specular0, lt.specular1, lt.diffuse, lt.ambient]
            .iter()
            .enumerate()
        {
            for (c, &v) in col.iter().enumerate() {
                put(e + n as u32, c, u32::from(v));
            }
        }
        for c in 0..3 {
            put(e + 4, c, half(lt.position[c]).to_bits());
            put(e + 5, c, fix13(lt.spot_direction[c]).to_bits());
        }
        put(e + 6, 0, f20(lt.atten_bias).to_bits());
        put(e + 6, 1, f20(lt.atten_scale).to_bits());
    }
    let mut table = |dst: usize, src: usize| {
        for i in 0..256 {
            let w = l.luts.get(src * 256 + i).copied().unwrap_or(0) & 0xff_ffff;
            d[4 * lut_base as usize + dst * 256 + i] = w;
        }
    };
    for t in [0, 1, 3, 4, 5, 6] {
        table(t, t);
    }
    for (k, &id) in ids.iter().enumerate() {
        table(8 + k, 8 + id);
        table(16 + k, 16 + id);
    }
}

/// The arithmetic the lighting equations are written in.
pub(crate) trait Ar {
    type V: Copy;
    fn k(&mut self, v: f32) -> Self::V;
    fn add(&mut self, a: Self::V, b: Self::V) -> Self::V;
    fn sub(&mut self, a: Self::V, b: Self::V) -> Self::V;
    fn mul(&mut self, a: Self::V, b: Self::V) -> Self::V;
    fn div(&mut self, a: Self::V, b: Self::V) -> Self::V;
    fn sqrt(&mut self, a: Self::V) -> Self::V;
    fn floor(&mut self, a: Self::V) -> Self::V;
    fn min(&mut self, a: Self::V, b: Self::V) -> Self::V;
    fn max(&mut self, a: Self::V, b: Self::V) -> Self::V;
    fn abs(&mut self, a: Self::V) -> Self::V;
    /// `c > 0 ? a : b`.
    fn pos(&mut self, c: Self::V, a: Self::V, b: Self::V) -> Self::V;
    /// `c < 0 ? a : b`.
    fn neg(&mut self, c: Self::V, a: Self::V, b: Self::V) -> Self::V;
    /// Data word (element `e`, component `c`), an 8-bit value over 255.
    fn color(&mut self, e: u32, c: u32) -> Self::V;
    /// Data word holding f32 bits.
    fn float(&mut self, e: u32, c: u32) -> Self::V;
    /// Entry `index` (a float holding 0..255) of table `t`: the value
    /// (over 4096) and the signed difference (over 2048).
    fn lut(&mut self, t: u32, index: Self::V) -> (Self::V, Self::V);
    fn quat(&mut self) -> [Self::V; 4];
    fn view(&mut self) -> [Self::V; 3];
    /// Texture unit `u` as four floats over 255.
    fn tex(&mut self, u: u8) -> Result<[Self::V; 4], crate::frag::Unsupported>;
}

type V3<V> = [V; 3];
type Colors<V> = ([V; 4], [V; 4]);

fn dot<A: Ar>(a: &mut A, x: V3<A::V>, y: V3<A::V>) -> A::V {
    let p0 = a.mul(x[0], y[0]);
    let p1 = a.mul(x[1], y[1]);
    let p2 = a.mul(x[2], y[2]);
    let s = a.add(p0, p1);
    a.add(s, p2)
}

fn len<A: Ar>(a: &mut A, x: V3<A::V>) -> A::V {
    let d = dot(a, x, x);
    a.sqrt(d)
}

fn scale3<A: Ar>(a: &mut A, x: V3<A::V>, by: A::V) -> V3<A::V> {
    x.map(|v| a.div(v, by))
}

fn norm<A: Ar>(a: &mut A, x: V3<A::V>) -> (V3<A::V>, A::V) {
    let l = len(a, x);
    (scale3(a, x, l), l)
}

fn add3<A: Ar>(a: &mut A, x: V3<A::V>, y: V3<A::V>) -> V3<A::V> {
    [0, 1, 2].map(|i| a.add(x[i], y[i]))
}

fn cross<A: Ar>(a: &mut A, x: V3<A::V>, y: V3<A::V>) -> V3<A::V> {
    [(1, 2), (2, 0), (0, 1)].map(|(i, j)| {
        let p = a.mul(x[i], y[j]);
        let q = a.mul(x[j], y[i]);
        a.sub(p, q)
    })
}

/// `q v q*` for a unit quaternion (x, y, z, w = real part):
/// `t = 2 (u × v)`, `v + w t + u × t`.
fn rotate<A: Ar>(a: &mut A, q: [A::V; 4], v: V3<A::V>) -> V3<A::V> {
    let u = [q[0], q[1], q[2]];
    let c = cross(a, u, v);
    let two = a.k(2.0);
    let t = c.map(|x| a.mul(two, x));
    let wt = t.map(|x| a.mul(q[3], x));
    let ut = cross(a, u, t);
    let s = add3(a, v, wt);
    add3(a, s, ut)
}

fn lut_scale(s: u8) -> f32 {
    match s {
        1 => 2.0,
        2 => 4.0,
        3 => 8.0,
        6 => 0.25,
        7 => 0.5,
        _ => 1.0,
    }
}

/// Table `t` at `x`: signed (index `floor(128 x)` in -128..127, the low
/// 8 bits as the entry) when `raw`, else `|x|` unsigned (`floor(256 |x|)`
/// in 0..255); `value + difference (s - floor s)`.
fn sample<A: Ar>(a: &mut A, t: u32, x: A::V, raw: bool) -> A::V {
    let (s, i) = if raw {
        let lo = a.k(-1.0);
        let hi = a.k(1.0);
        let x = a.max(x, lo);
        let x = a.min(x, hi);
        let n = a.k(128.0);
        let s = a.mul(x, n);
        let f = a.floor(s);
        let lo = a.k(-128.0);
        let hi = a.k(127.0);
        let f = a.max(f, lo);
        (s, a.min(f, hi))
    } else {
        let x = a.abs(x);
        let hi = a.k(1.0);
        let x = a.min(x, hi);
        let n = a.k(256.0);
        let s = a.mul(x, n);
        let f = a.floor(s);
        let hi = a.k(255.0);
        (s, a.min(f, hi))
    };
    let frac = a.sub(s, i);
    let idx = if raw {
        let wrap = a.k(256.0);
        let w = a.add(i, wrap);
        a.neg(i, w, i)
    } else {
        i
    };
    let (v, d) = a.lut(t, idx);
    let p = a.mul(d, frac);
    a.add(v, p)
}

/// The fragment primary and secondary colours (RGBA floats, unclamped).
pub(crate) fn lighting<A: Ar>(
    a: &mut A,
    c: &LightConfig,
    lut_base: u32,
) -> Result<Colors<A::V>, crate::frag::Unsupported> {
    use crate::frag::Unsupported;
    let avail = available(c.env)
        .ok_or_else(|| Unsupported(format!("light environment configuration {}", c.env)))?;
    if c.bump_mode == 3 {
        return Err(Unsupported("bump mode 3".into()));
    }
    let one = a.k(1.0);
    let zero = a.k(0.0);
    let q = a.quat();
    let ql = {
        let p: [A::V; 4] = q.map(|x| a.mul(x, x));
        let s = a.add(p[0], p[1]);
        let s = a.add(s, p[2]);
        let s = a.add(s, p[3]);
        a.sqrt(s)
    };
    let q = q.map(|x| a.div(x, ql));
    let view = a.view();
    let (vn, _) = norm(a, view);
    let z = [zero, zero, one];
    let x = [one, zero, zero];
    let perturb = if c.bump_mode != 0 {
        let t = a.tex(c.bump_unit)?;
        let two = a.k(2.0);
        let mut p = [0, 1, 2].map(|i| {
            let d = a.mul(t[i], two);
            a.sub(d, one)
        });
        if c.bump_renorm {
            let xx = a.mul(p[0], p[0]);
            let yy = a.mul(p[1], p[1]);
            let s = a.add(xx, yy);
            let r = a.sub(one, s);
            let r = a.max(r, zero);
            p[2] = a.sqrt(r);
        }
        Some(p)
    } else {
        None
    };
    let (nl_local, tl_local) = match (c.bump_mode, perturb) {
        (1, Some(p)) => (p, x),
        (2, Some(p)) => (z, p),
        _ => (z, x),
    };
    let n = rotate(a, q, nl_local);
    let t = rotate(a, q, tl_local);
    let shadow = if c.shadow {
        let s = a.tex(c.shadow_unit)?;
        Some(if c.shadow_invert {
            s.map(|v| a.sub(one, v))
        } else {
            s
        })
    } else {
        None
    };
    let mut prim: [A::V; 3] = [0, 1, 2].map(|k| a.color(LIGHT_AMBIENT, k));
    let mut sec = [zero; 3];
    let mut fr = one;
    let nv = dot(a, n, vn);
    for (i, s) in c
        .slots
        .iter()
        .enumerate()
        .take(usize::from(c.num.clamp(1, 8)))
    {
        let e = LIGHTS + LIGHT_STRIDE * i as u32;
        let p = [0, 1, 2].map(|k| a.float(e + 4, k));
        let lv = if s.directional { p } else { add3(a, p, view) };
        let (l, dist) = norm(a, lv);
        let hv = add3(a, l, vn);
        let (h, _) = norm(a, hv);
        let nl_raw = dot(a, n, l);
        let nl = if s.two_sided {
            a.abs(nl_raw)
        } else {
            a.max(nl_raw, zero)
        };
        let mut memo: [Option<A::V>; 6] = [None; 6];
        let mut inp = |a: &mut A, sel: u8| -> A::V {
            let sel = if sel > 5 { 0 } else { sel };
            if let Some(v) = memo[usize::from(sel)] {
                return v;
            }
            let v = match sel {
                input::NH => dot(a, n, h),
                input::VH => dot(a, vn, h),
                input::NV => nv,
                input::LN => nl_raw,
                input::SP => {
                    let sd = [0, 1, 2].map(|k| a.float(e + 5, k));
                    dot(a, l, sd)
                }
                _ => {
                    let nh = dot(a, n, h);
                    let m = n.map(|v| a.mul(nh, v));
                    let hp = [0, 1, 2].map(|k| a.sub(h[k], m[k]));
                    let hl = len(a, hp);
                    let th = dot(a, t, hp);
                    let cp = a.div(th, hl);
                    a.pos(hl, cp, zero)
                }
            };
            memo[usize::from(sel)] = Some(v);
            v
        };
        let mut lookup = |a: &mut A, k: usize, table: u32| -> A::V {
            let x = inp(a, c.input[k]);
            let v = sample(a, table, x, c.raw >> k & 1 != 0);
            match lut_scale(c.scale[k]) {
                1.0 => v,
                f => {
                    let f = a.k(f);
                    a.mul(v, f)
                }
            }
        };
        let tab = |k: usize| lut_base * 4 + 256 * k as u32;
        let d0 = if c.lut_on(slot::D0) {
            lookup(a, slot::D0, tab(0))
        } else {
            one
        };
        let d1 = if c.lut_on(slot::D1) {
            lookup(a, slot::D1, tab(1))
        } else {
            one
        };
        let rr = if c.lut_on(slot::RR) {
            lookup(a, slot::RR, tab(6))
        } else {
            one
        };
        let rg = if c.lut_on(slot::RG) {
            lookup(a, slot::RG, tab(5))
        } else if c.lut_on(slot::RR) {
            rr
        } else {
            one
        };
        let rb = if c.lut_on(slot::RB) {
            lookup(a, slot::RB, tab(4))
        } else if c.lut_on(slot::RR) {
            rr
        } else {
            one
        };
        if c.lut_on(slot::FR) {
            fr = lookup(a, slot::FR, tab(3));
        }
        let spot = if s.spot && avail >> slot::SP & 1 != 0 {
            lookup(a, slot::SP, tab(8 + i))
        } else {
            one
        };
        let atten = if s.atten && !s.directional {
            let bias = a.float(e + 6, 0);
            let sc = a.float(e + 6, 1);
            let m = a.mul(sc, dist);
            let x = a.add(bias, m);
            let x = a.max(x, zero);
            let x = a.min(x, one);
            sample(a, tab(16 + i), x, false)
        } else {
            one
        };
        let geo = if s.geo0 || s.geo1 {
            let lh = dot(a, l, h);
            let lh2 = a.mul(lh, lh);
            let g = a.div(nl, lh2);
            a.pos(lh2, g, zero)
        } else {
            one
        };
        let g0 = if s.geo0 { geo } else { one };
        let g1 = if s.geo1 { geo } else { one };
        let clamp = if c.clamp_highlights {
            a.pos(nl_raw, one, zero)
        } else {
            one
        };
        let factor = a.mul(spot, atten);
        let sh = if s.shadow { shadow } else { None };
        let refl = [rr, rg, rb];
        for ch in 0..3u32 {
            let k = ch as usize;
            let dif = a.color(e + 2, ch);
            let mut dif = a.mul(dif, nl);
            if let (Some(sv), true) = (sh, c.shadow_primary) {
                dif = a.mul(dif, sv[k]);
            }
            let amb = a.color(e + 3, ch);
            let pa = a.add(amb, dif);
            let pa = a.mul(pa, factor);
            prim[k] = a.add(prim[k], pa);
            let s0 = a.color(e, ch);
            let s0 = a.mul(s0, d0);
            let s0 = a.mul(s0, g0);
            let s1 = a.color(e + 1, ch);
            let s1 = a.mul(s1, refl[k]);
            let s1 = a.mul(s1, d1);
            let s1 = a.mul(s1, g1);
            let sp = a.add(s0, s1);
            let mut sp = a.mul(sp, clamp);
            if let (Some(sv), true) = (sh, c.shadow_secondary) {
                sp = a.mul(sp, sv[k]);
            }
            let sp = a.mul(sp, factor);
            sec[k] = a.add(sec[k], sp);
        }
    }
    let mut pa = if c.fresnel & 1 != 0 { fr } else { one };
    let mut sa = if c.fresnel & 2 != 0 { fr } else { one };
    if let (Some(sv), true) = (shadow, c.shadow_alpha) {
        pa = a.mul(pa, sv[3]);
        sa = a.mul(sa, sv[3]);
    }
    Ok((
        [prim[0], prim[1], prim[2], pa],
        [sec[0], sec[1], sec[2], sa],
    ))
}

/// The f32 arithmetic of [`Ar`], over `frag::data` words and the inputs.
pub(crate) struct Host<'a> {
    pub data: &'a [u32],
    pub quat: [f32; 4],
    pub view: [f32; 3],
    pub tex: [[u8; 4]; 4],
}

impl Ar for Host<'_> {
    type V = f32;
    fn k(&mut self, v: f32) -> f32 {
        v
    }
    fn add(&mut self, a: f32, b: f32) -> f32 {
        a + b
    }
    fn sub(&mut self, a: f32, b: f32) -> f32 {
        a - b
    }
    fn mul(&mut self, a: f32, b: f32) -> f32 {
        a * b
    }
    fn div(&mut self, a: f32, b: f32) -> f32 {
        a / b
    }
    fn sqrt(&mut self, a: f32) -> f32 {
        a.sqrt()
    }
    fn floor(&mut self, a: f32) -> f32 {
        a.floor()
    }
    fn min(&mut self, a: f32, b: f32) -> f32 {
        a.min(b)
    }
    fn max(&mut self, a: f32, b: f32) -> f32 {
        a.max(b)
    }
    fn abs(&mut self, a: f32) -> f32 {
        a.abs()
    }
    fn pos(&mut self, c: f32, a: f32, b: f32) -> f32 {
        if c > 0.0 { a } else { b }
    }
    fn neg(&mut self, c: f32, a: f32, b: f32) -> f32 {
        if c < 0.0 { a } else { b }
    }
    fn color(&mut self, e: u32, c: u32) -> f32 {
        let w = self.data.get((4 * e + c) as usize).copied().unwrap_or(0);
        w as f32 * (1.0 / 255.0)
    }
    fn float(&mut self, e: u32, c: u32) -> f32 {
        f32::from_bits(self.data.get((4 * e + c) as usize).copied().unwrap_or(0))
    }
    fn lut(&mut self, t: u32, index: f32) -> (f32, f32) {
        let w = self
            .data
            .get((t + index as u32) as usize)
            .copied()
            .unwrap_or(0);
        lut_word(w)
    }
    fn quat(&mut self) -> [f32; 4] {
        self.quat
    }
    fn view(&mut self) -> [f32; 3] {
        self.view
    }
    fn tex(&mut self, u: u8) -> Result<[f32; 4], crate::frag::Unsupported> {
        Ok(self.tex[usize::from(u & 3)].map(|v| f32::from(v) * (1.0 / 255.0)))
    }
}

/// An entry's (value, signed difference): bits 0-11 over 4096, bits 12-22
/// over 2048 with bit 23 the sign.
pub fn lut_word(w: u32) -> (f32, f32) {
    let v = (w & 0xfff) as f32 * (1.0 / 4096.0);
    let d = (w >> 12 & 0x7ff) as f32 * (1.0 / 2048.0);
    (v, if w >> 23 & 1 != 0 { -d } else { d })
}
