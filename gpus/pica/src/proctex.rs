//! The procedural texture (texture unit 3): noise on the coordinates, the
//! shift, the U and V clamp modes, the base function `G(u, v)`, the
//! mapping tables `F(g)` and the colour table, with separate alpha.
//!
//! [`ProcTexConfig`] is the part of `GPUREG_TEXUNIT3_PROCTEX0..5` that
//! changes the code (part of `frag::Config`); the noise parameters, the
//! colour table's offset and width and the five tables are data
//! ([`put_data`]). The steps are written once over an arithmetic trait
//! ([`Pt`]) that `frag` implements as SPIR-V and [`texel`] as f32, so the
//! compute form and the Rust reference run the same operations in the same
//! order. README.md ("Procedural texture") says which rules 3dbrew and
//! citro3d document and which are assumed.

use crate::light::{Ar, half};
use crate::regs::ProcTex;

/// The code-shaping fields of `GPUREG_TEXUNIT3_PROCTEX0` and `PROCTEX4`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct ProcTexConfig {
    /// The texture coordinate the unit reads (`GPUREG_TEXUNIT_CONFIG`
    /// bits 8-9).
    pub coord: u8,
    /// 0 clamp to zero, 1 clamp to edge, 2 symmetrical repeat, 3 mirrored
    /// repeat, 4 pulse.
    pub u_clamp: u8,
    pub v_clamp: u8,
    /// 0 U, 1 U², 2 V, 3 V², 4 (U + V) / 2, 5 (U² + V²) / 2,
    /// 6 sqrt(U² + V²), 7 min, 8 max, 9 rmax.
    pub rgb_func: u8,
    pub alpha_func: u8,
    pub separate_alpha: bool,
    pub noise: bool,
    /// 0 none, 1 odd, 2 even.
    pub u_shift: u8,
    pub v_shift: u8,
    /// 0 nearest, 1 linear, 2-5 the mipmap filters.
    pub filter: u8,
}

impl ProcTexConfig {
    pub fn of(p: &ProcTex, coord: u8) -> ProcTexConfig {
        ProcTexConfig {
            coord: coord.min(2),
            u_clamp: p.u_clamp,
            v_clamp: p.v_clamp,
            rgb_func: p.rgb_func,
            alpha_func: if p.separate_alpha { p.alpha_func } else { 0 },
            separate_alpha: p.separate_alpha,
            noise: p.noise,
            u_shift: p.u_shift,
            v_shift: p.v_shift,
            filter: p.min_filter,
        }
    }

    /// A canonical word encoding.
    pub fn words(&self) -> [u32; 2] {
        [
            u32::from(self.u_clamp)
                | u32::from(self.v_clamp) << 3
                | u32::from(self.rgb_func) << 6
                | u32::from(self.alpha_func) << 10
                | u32::from(self.separate_alpha) << 14
                | u32::from(self.noise) << 15
                | u32::from(self.u_shift) << 16
                | u32::from(self.v_shift) << 18,
            u32::from(self.filter) | u32::from(self.coord) << 8,
        ]
    }

    /// Whether the colour table is read with linear interpolation.
    pub fn linear(&self) -> bool {
        self.filter & 1 != 0 && self.filter <= 5
    }
}

/// Parameter numbers ([`Pt::pt_param`]): f32 values in two `uvec4`s at
/// `frag::DATA_PROCTEX`.
pub const P_U_AMP: u32 = 0;
pub const P_V_AMP: u32 = 1;
pub const P_U_FREQ: u32 = 2;
pub const P_V_FREQ: u32 = 3;
pub const P_U_PHASE: u32 = 4;
pub const P_V_PHASE: u32 = 5;
pub const P_OFFSET: u32 = 6;
pub const P_WIDTH: u32 = 7;
/// Data elements the parameters take.
pub const DATA_ELEMENTS: u32 = 2;

/// The tables, as word offsets inside the procedural block of the table
/// buffer: noise, RGB map and alpha map (128 entries), colour and colour
/// difference (256).
pub const T_NOISE: u32 = 0;
pub const T_RGB: u32 = 128;
pub const T_ALPHA: u32 = 256;
pub const T_COLOR: u32 = 384;
pub const T_DIFF: u32 = 640;
/// The block's length in `uvec4`s.
pub const LUT_LEN: u32 = 896 / 4;

/// A fixed1.3.12 noise amplitude.
pub fn amplitude(v: u16) -> f32 {
    f32::from(v as i16) / 4096.0
}

/// Writes the parameters at element `data_base` and the tables at word
/// `lut_word` of `d`.
pub fn put_data(p: &ProcTex, d: &mut [u32], data_base: u32, lut_word: u32) {
    let params = [
        amplitude(p.u_amp),
        amplitude(p.v_amp),
        half(p.u_freq),
        half(p.v_freq),
        half(p.u_phase),
        half(p.v_phase),
        f32::from(p.offset[0]),
        f32::from(p.width),
    ];
    for (k, v) in params.iter().enumerate() {
        d[4 * data_base as usize + k] = v.to_bits();
    }
    let base = lut_word as usize;
    let mut copy = |dst: u32, table: usize, n: usize| {
        for i in 0..n {
            d[base + dst as usize + i] = p.luts.get(table * 256 + i).copied().unwrap_or(0);
        }
    };
    copy(T_NOISE, 0, 128);
    copy(T_RGB, 2, 128);
    copy(T_ALPHA, 3, 128);
    copy(T_COLOR, 4, 256);
    copy(T_DIFF, 5, 256);
}

/// What the procedural texture needs beyond [`Ar`].
pub(crate) trait Pt: Ar {
    /// The interpolated texture coordinate (u, v).
    fn pt_uv(&mut self) -> [Self::V; 2];
    /// Parameter `k` (`P_*`).
    fn pt_param(&mut self, k: u32) -> Self::V;
    /// Entry `index` (an integer value) of the 12-bit table at word `t`
    /// (`T_NOISE`, `T_RGB`, `T_ALPHA`): (value, signed difference), both
    /// over 4096.
    fn pt_lut(&mut self, t: u32, index: Self::V) -> (Self::V, Self::V);
    /// Colour table entry `index` (0..255): the 8-bit channels and the
    /// signed half differences.
    fn pt_color(&mut self, index: Self::V) -> ([Self::V; 4], [Self::V; 4]);
    /// The noise gradient of lattice point (x, y) (integer values), 0..3.
    fn pt_hash(&mut self, x: Self::V, y: Self::V) -> Self::V;
}

fn clamp01<A: Ar>(a: &mut A, x: A::V) -> A::V {
    let z = a.k(0.0);
    let one = a.k(1.0);
    let x = a.max(x, z);
    a.min(x, one)
}

fn frac<A: Ar>(a: &mut A, x: A::V) -> A::V {
    let f = a.floor(x);
    a.sub(x, f)
}

/// `table(x)` for `x` in [0, 1]: index `min(floor(128 x), 127)`, value
/// plus difference times the rest.
fn map<A: Pt>(a: &mut A, t: u32, x: A::V) -> A::V {
    let n = a.k(128.0);
    let s = a.mul(x, n);
    let i = a.floor(s);
    let top = a.k(127.0);
    let i = a.min(i, top);
    let f = a.sub(s, i);
    let (v, d) = a.pt_lut(t, i);
    let p = a.mul(d, f);
    a.add(v, p)
}

/// 0 or 1: the parity of the integer part of `x`.
fn parity<A: Ar>(a: &mut A, x: A::V) -> A::V {
    let i = a.floor(x);
    let h = a.k(0.5);
    let q = a.mul(i, h);
    let q = a.floor(q);
    let two = a.k(2.0);
    let q = a.mul(q, two);
    a.sub(i, q)
}

fn noise<A: Pt>(a: &mut A, u: A::V, v: A::V) -> A::V {
    let fu = a.pt_param(P_U_FREQ);
    let fv = a.pt_param(P_V_FREQ);
    let pu = a.pt_param(P_U_PHASE);
    let pv = a.pt_param(P_V_PHASE);
    let x = a.mul(u, fu);
    let x = a.add(x, pu);
    let y = a.mul(v, fv);
    let y = a.add(y, pv);
    let ix = a.floor(x);
    let iy = a.floor(y);
    let fx = a.sub(x, ix);
    let fy = a.sub(y, iy);
    let wx = map(a, T_NOISE, fx);
    let wy = map(a, T_NOISE, fy);
    let mut d = [[fx; 2]; 2];
    for (dy, row) in d.iter_mut().enumerate() {
        for (dx, slot) in row.iter_mut().enumerate() {
            let ox = a.k(dx as f32);
            let oy = a.k(dy as f32);
            let cx = a.add(ix, ox);
            let cy = a.add(iy, oy);
            let h = a.pt_hash(cx, cy);
            let half = a.k(0.5);
            let b1 = a.mul(h, half);
            let b1 = a.floor(b1);
            let two = a.k(2.0);
            let b0 = a.mul(b1, two);
            let b0 = a.sub(h, b0);
            let one = a.k(1.0);
            let sx = a.mul(b0, two);
            let sx = a.sub(one, sx);
            let sy = a.mul(b1, two);
            let sy = a.sub(one, sy);
            let rx = a.sub(fx, ox);
            let ry = a.sub(fy, oy);
            let px = a.mul(sx, rx);
            let py = a.mul(sy, ry);
            *slot = a.add(px, py);
        }
    }
    let lerp = |a: &mut A, p: A::V, q: A::V, w: A::V| {
        let t = a.sub(q, p);
        let t = a.mul(t, w);
        a.add(p, t)
    };
    let n0 = lerp(a, d[0][0], d[0][1], wx);
    let n1 = lerp(a, d[1][0], d[1][1], wx);
    lerp(a, n0, n1, wy)
}

fn clamp_mode<A: Ar>(a: &mut A, mode: u8, x: A::V) -> A::V {
    match mode {
        0 => {
            let z = a.k(0.0);
            let one = a.k(1.0);
            let over = a.sub(x, one);
            let hi = a.pos(over, z, x);
            a.neg(x, z, hi)
        }
        2 => frac(a, x),
        3 => {
            let h = a.k(0.5);
            let q = a.mul(x, h);
            let q = a.floor(q);
            let two = a.k(2.0);
            let q = a.mul(q, two);
            let m = a.sub(x, q);
            let one = a.k(1.0);
            let over = a.sub(m, one);
            let back = a.sub(two, m);
            a.pos(over, back, m)
        }
        4 => {
            let f = frac(a, x);
            let h = a.k(0.5);
            let t = a.sub(f, h);
            let z = a.k(0.0);
            let one = a.k(1.0);
            a.neg(t, z, one)
        }
        _ => clamp01(a, x),
    }
}

fn base<A: Ar>(a: &mut A, f: u8, u: A::V, v: A::V) -> A::V {
    let h = a.k(0.5);
    let g = match f {
        1 => a.mul(u, u),
        2 => v,
        3 => a.mul(v, v),
        4 => {
            let s = a.add(u, v);
            a.mul(s, h)
        }
        5 | 6 | 9 => {
            let uu = a.mul(u, u);
            let vv = a.mul(v, v);
            let s = a.add(uu, vv);
            match f {
                5 => a.mul(s, h),
                6 => a.sqrt(s),
                _ => {
                    let r = a.sqrt(s);
                    let m = a.add(u, v);
                    let m = a.mul(m, h);
                    let t = a.add(m, r);
                    a.mul(t, h)
                }
            }
        }
        7 => a.min(u, v),
        8 => a.max(u, v),
        _ => u,
    };
    clamp01(a, g)
}

/// `round(clamp(x, 0, 255))` as an integer value.
fn to8<A: Ar>(a: &mut A, x: A::V) -> A::V {
    let z = a.k(0.0);
    let top = a.k(255.0);
    let x = a.max(x, z);
    let x = a.min(x, top);
    let h = a.k(0.5);
    let x = a.add(x, h);
    a.floor(x)
}

/// The texel in 8-bit units (integer values).
pub(crate) fn sample<A: Pt>(a: &mut A, c: &ProcTexConfig) -> [A::V; 4] {
    let [mut u, mut v] = a.pt_uv();
    if c.noise {
        let n = noise(a, u, v);
        let au = a.pt_param(P_U_AMP);
        let av = a.pt_param(P_V_AMP);
        let du = a.mul(au, n);
        let dv = a.mul(av, n);
        u = a.add(u, du);
        v = a.add(v, dv);
    }
    let pv = parity(a, v);
    let pu = parity(a, u);
    let shift = |a: &mut A, mode: u8, x: A::V, p: A::V| {
        let h = a.k(0.5);
        match mode {
            1 => {
                let s = a.mul(p, h);
                a.add(x, s)
            }
            2 => {
                let one = a.k(1.0);
                let q = a.sub(one, p);
                let s = a.mul(q, h);
                a.add(x, s)
            }
            _ => x,
        }
    };
    let su = shift(a, c.u_shift, u, pv);
    let sv = shift(a, c.v_shift, v, pu);
    let u = clamp_mode(a, c.u_clamp, su);
    let v = clamp_mode(a, c.v_clamp, sv);
    let g = base(a, c.rgb_func, u, v);
    let f = map(a, T_RGB, g);
    let f = clamp01(a, f);
    let width = a.pt_param(P_WIDTH);
    let offset = a.pt_param(P_OFFSET);
    let x = a.mul(f, width);
    let i = a.floor(x);
    let one = a.k(1.0);
    let z = a.k(0.0);
    let last = a.sub(width, one);
    let last = a.max(last, z);
    let i = a.min(i, last);
    let fr = a.sub(x, i);
    let fr = clamp01(a, fr);
    let e = a.add(offset, i);
    let w = a.k(1.0 / 256.0);
    let q = a.mul(e, w);
    let q = a.floor(q);
    let n = a.k(256.0);
    let q = a.mul(q, n);
    let e = a.sub(e, q);
    let (col, diff) = a.pt_color(e);
    let linear = c.linear();
    let mut out = col;
    if linear {
        for k in 0..4 {
            let two = a.k(2.0);
            let d = a.mul(diff[k], two);
            let d = a.mul(d, fr);
            out[k] = a.add(col[k], d);
        }
    }
    let mut out = out.map(|x| to8(a, x));
    if c.separate_alpha {
        let g = base(a, c.alpha_func, u, v);
        let f = map(a, T_ALPHA, g);
        let k = a.k(255.0);
        let f = a.mul(f, k);
        out[3] = to8(a, f);
    }
    out
}

fn sext(v: u32, bits: u32) -> i32 {
    ((v << (32 - bits)) as i32) >> (32 - bits)
}

/// The noise hash of lattice point (x, y): relift's choice (the
/// hardware's is not documented).
pub fn hash(x: i32, y: i32) -> u32 {
    let a = (x as u32).wrapping_mul(0x8da6_b343) ^ (y as u32).wrapping_mul(0xd816_3841);
    let a = (a ^ a >> 13).wrapping_mul(0x85eb_ca6b);
    (a ^ a >> 16) >> 30
}

/// The f32 arithmetic of [`Pt`] over `frag::data` words.
pub(crate) struct Host<'a> {
    pub inner: crate::light::Host<'a>,
    pub uv: [f32; 2],
    pub data_base: u32,
    pub lut_word: u32,
}

impl Host<'_> {
    fn word(&self, w: u32) -> u32 {
        self.inner
            .data
            .get((self.lut_word + w) as usize)
            .copied()
            .unwrap_or(0)
    }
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
        self.inner.color(e, c)
    }
    fn float(&mut self, e: u32, c: u32) -> f32 {
        self.inner.float(e, c)
    }
    fn lut(&mut self, t: u32, index: f32) -> (f32, f32) {
        self.inner.lut(t, index)
    }
    fn quat(&mut self) -> [f32; 4] {
        self.inner.quat()
    }
    fn view(&mut self) -> [f32; 3] {
        self.inner.view()
    }
    fn tex(&mut self, u: u8) -> Result<[f32; 4], crate::frag::Unsupported> {
        self.inner.tex(u)
    }
}

impl Pt for Host<'_> {
    fn pt_uv(&mut self) -> [f32; 2] {
        self.uv
    }
    fn pt_param(&mut self, k: u32) -> f32 {
        let i = (4 * self.data_base + k) as usize;
        f32::from_bits(self.inner.data.get(i).copied().unwrap_or(0))
    }
    fn pt_lut(&mut self, t: u32, index: f32) -> (f32, f32) {
        let w = self.word(t + index as u32);
        let k = 1.0 / 4096.0;
        ((w & 0xfff) as f32 * k, sext(w >> 12, 12) as f32 * k)
    }
    fn pt_color(&mut self, index: f32) -> ([f32; 4], [f32; 4]) {
        let i = index as u32;
        let c = self.word(T_COLOR + i);
        let d = self.word(T_DIFF + i);
        (
            [0, 8, 16, 24].map(|s| (c >> s & 255) as f32),
            [0, 8, 16, 24].map(|s| sext(d >> s, 8) as f32),
        )
    }
    fn pt_hash(&mut self, x: f32, y: f32) -> f32 {
        hash(x as i32, y as i32) as f32
    }
}

/// The procedural texel of `c` at `uv` on `frag::data` words, in Rust.
pub fn texel(c: &ProcTexConfig, data: &[u32], uv: [f32; 2]) -> [u8; 4] {
    let mut h = Host {
        inner: crate::light::Host {
            data,
            quat: [0.0; 4],
            view: [0.0; 3],
            tex: [[0; 4]; 4],
        },
        uv,
        data_base: crate::frag::DATA_PROCTEX,
        lut_word: 4 * crate::frag::DATA_PT_LUT,
    };
    sample(&mut h, c).map(|x| x as u8)
}
