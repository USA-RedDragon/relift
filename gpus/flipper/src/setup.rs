//! Triangle setup: a draw's transformed vertices ([`xf`]) put together
//! into primitives, culled, clipped ([`clip`]), divided by w and turned
//! into the rasterizer's form: triangles on the 1/16-pixel grid, each with
//! its attribute planes.
//!
//! The rasterizer reads every attribute from a plane over the screen,
//! `f0 + dfdx * dx + dfdy * dy`, evaluated at the point 0.495 px right of
//! and below each pixel's corner, measured from vertex 0's unrounded
//! position. Colours are screen-linear planes of the 8-bit vertex colours
//! (no w), truncated to 8 bits per pixel; texture coordinates are
//! perspective-correct: s/w, t/w, q/w and 1/w are each planes, divided
//! per pixel. The fragment program evaluates the planes this module
//! writes (see [`crate::shader::fragment`]).
//!
//! Rules (Dolphin's software renderer, the oracle; facts from
//! Source/Core/VideoBackends/Software, no code taken; see also
//! gx/RULES-dolphin-sw.md in the lane notes):
//! - primitive assembly (SetupUnit.cpp:61-169): quads (0 1 2) (0 2 3),
//!   strips (k, k+1, k+2) for even k and (k, k+2, k+1) for odd, fans
//!   (0, i-1, i), lines in pairs, line strips (i-1, i), points;
//! - culling (Clipper.cpp:288-327, :523-545): a triangle wholly outside
//!   one clip plane is dropped; the backface test is on clip x, y and w
//!   (inverted for a positive viewport height); GEN_MODE bits 14-15 cull
//!   back (1), front (2) or all (3); a back face is drawn as (v0, v2, v1);
//! - screen position (Clipper.cpp:547-556): x / w * wd + xorig, likewise
//!   y and z, all in single precision;
//! - coverage (Rasterizer.cpp:332-338): `iround(16 * (x - x_off)) - 9`
//!   in 28.4, a pixel covered when its corner is strictly inside;
//! - planes (Rasterizer.cpp:27-96, :378-400): the slope context from
//!   vertex 0, `x0 = (X1 + 15) >> 4`, `xOff = (x0 - (v0.x - x_off)) +
//!   0.495`; `1/w` for w, colours as they are, texture coordinates times
//!   `1/w`;
//! - lines and points (Clipper.cpp:382-511): two triangles each, the line
//!   widened by `size / 12` pixels across its major axis, a point
//!   `size / 12` each way; texture coordinate offsets (BP 0x22 bits 16-21,
//!   BP 0x30 + 2n bits 18 and 19).

use alloc::vec::Vec;

use crate::clip;
use crate::config::Config;
use crate::gpu::scissor;
use crate::shader::{LOC_OFFSETS, VERTEX_FLOATS};
use crate::state::State;
use crate::xf::{self, Vert};
use crate::{Primitive, Unsupported};

/// A vertex after the divide by w: its screen position too.
#[derive(Clone, Copy, Debug)]
struct Sv {
    v: Vert,
    screen: [f32; 3],
}

/// The planes a triangle carries: 1/w, then the colours of each channel
/// (R, G, B, A), then s, t and q of each texture coordinate, then the
/// depth.
pub fn plane_count(c: &Config) -> usize {
    2 + 4 * c.channels.len() + 3 * c.texgens.len()
}

/// The plane of the depth (screen z, 0 to 16777215).
pub fn z_plane(c: &Config) -> usize {
    plane_count(c) - 1
}

/// Words a triangle's record takes: x0, y0 (s32), xOff, yOff (f32), then
/// f0, dfdx, dfdy (f32) of each plane.
pub fn record_words(c: &Config) -> usize {
    4 + 3 * plane_count(c)
}

/// The plane of colour channel `k`, component `comp`.
pub fn color_plane(k: usize, comp: usize) -> usize {
    1 + 4 * k + comp
}

/// The plane of texture coordinate `n`, component `j` (s, t, q).
pub fn tex_plane(c: &Config, n: usize, j: usize) -> usize {
    1 + 4 * c.channels.len() + 3 * n + j
}

/// A draw set up: the vertices for the host's rasterizer (three a
/// triangle, [`VERTEX_FLOATS`] floats each: the position at location 0 as
/// clip coordinates for a viewport of [`VIEWPORT`], the triangle's number
/// at location 12) and the triangles' records ([`record_words`] each).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Setup {
    /// The vertices.
    pub vertices: Vec<f32>,
    /// The records, triangle by triangle.
    pub records: Vec<u32>,
}

/// The viewport the host draws the set-up vertices with: x, y, width and
/// height in EFB pixels (y downwards), then the depth range. Clip x and y
/// are EFB pixels over 2048 (y negated), exact for 1/16 pixels.
pub const VIEWPORT: [f32; 6] = [-2048.0, -2048.0, 4096.0, 4096.0, 0.0, 1.0];

/// `iround` of the oracle's rasterizer: truncate, then up when the part
/// cut off is at least one half (so -2.7 gives -2).
fn iround(x: f32) -> i32 {
    let t = x as i32;
    if x - t as f32 >= 0.5 { t + 1 } else { t }
}

/// Last finite depth plane, anchored at the producer's unrounded EFB
/// position (after its own scissor offset). Kept even across FIFO writes.
pub(crate) struct DepthPlane {
    origin: [f32; 2],
    slope: [f32; 3],
}

impl Default for DepthPlane {
    fn default() -> Self {
        Self {
            origin: [0.; 2],
            slope: [1., 0., 0.],
        }
    }
}

struct Ctx<'a> {
    depth: &'a mut DepthPlane,
    st: &'a State,
    c: &'a Config,
    vp: [f32; 6],
    off: (i32, i32),
    scissor: [i32; 4],
    out: Setup,
}

impl Ctx<'_> {
    fn divide(&self, v: &Vert) -> Sv {
        let [x, y, z, w] = v.proj;
        let winv = 1.0 / w;
        let [wd, ht, zr, xo, yo, fz] = self.vp;
        Sv {
            v: *v,
            screen: [x * winv * wd + xo, y * winv * ht + yo, z * winv * zr + fz],
        }
    }

    /// One slope (Rasterizer.cpp:57-74).
    fn slope(f: [f32; 3], d: [f32; 4]) -> [f32; 3] {
        let [dx10, dx20, dy10, dy20] = d;
        let d20 = f[2] - f[0];
        let d10 = f[1] - f[0];
        let a = d20 * dy10 - d10 * dy20;
        let b = dx20 * d10 - dx10 * d20;
        let c = dx20 * dy10 - dx10 * dy20;
        [f[0], a / c, b / c]
    }

    fn triangle(&mut self, v: [&Sv; 3], culled: bool) {
        let (xo, yo) = self.off;
        let d = [
            v[1].screen[0] - v[0].screen[0],
            v[2].screen[0] - v[0].screen[0],
            v[1].screen[1] - v[0].screen[1],
            v[2].screen[1] - v[0].screen[1],
        ];
        let x = v[0].screen[0] - xo as f32;
        let y = v[0].screen[1] - yo as f32;
        let z = if self.st.bp[0] & (1 << 19) == 0 {
            let slope = Self::slope(v.map(|v| v.screen[2]), d);
            if !slope.into_iter().all(f32::is_finite) {
                return;
            }
            *self.depth = DepthPlane {
                origin: [x, y],
                slope,
            };
            slope
        } else {
            let [px, py] = self.depth.origin;
            let [z, dx, dy] = self.depth.slope;
            [z + dx * (x - px) + dy * (y - py), dx, dy]
        };
        if culled {
            return;
        }
        let fixed = |s: f32, o: i32| iround(16.0 * (s - o as f32)) - 9;
        let xs = v.map(|v| fixed(v.screen[0], xo));
        let ys = v.map(|v| fixed(v.screen[1], yo));
        let lo = |p: [i32; 3]| (p[0].min(p[1]).min(p[2]) + 0xF) >> 4;
        let hi = |p: [i32; 3]| (p[0].max(p[1]).max(p[2]) + 0xF) >> 4;
        let [sx0, sy0, sx1, sy1] = self.scissor;
        // A sample near the edge can hit even when the centre misses.
        let pad = i32::from(self.st.bp[0] & (1 << 9) != 0 && self.st.bp[0x43] & 7 == 2);
        let (minx, maxx) = ((lo(xs) - pad).max(sx0), (hi(xs) + pad).min(sx1));
        let (miny, maxy) = ((lo(ys) - pad).max(sy0), (hi(ys) + pad).min(sy1));
        if minx >= maxx || miny >= maxy {
            return;
        }
        let x0 = (xs[0] + 0xF) >> 4;
        let y0 = (ys[0] + 0xF) >> 4;
        let x_off = (x0 as f32 - (v[0].screen[0] - xo as f32)) + 0.495;
        let y_off = (y0 as f32 - (v[0].screen[1] - yo as f32)) + 0.495;
        let tri = (self.out.records.len() / record_words(self.c)) as f32;
        self.out
            .records
            .extend([x0 as u32, y0 as u32, x_off.to_bits(), y_off.to_bits()]);
        let w = v.map(|v| 1.0 / v.v.proj[3]);
        let mut push = |f: [f32; 3]| {
            self.out.records.extend(Self::slope(f, d).map(f32::to_bits));
        };
        push(w);
        for k in 0..self.c.channels.len() {
            for comp in 0..4 {
                push(v.map(|v| f32::from(v.v.color[k][comp])));
            }
        }
        let ntex = self.c.texgens.len();
        let [tex0, tex1, tex2] = v.map(|v| &v.v.tex[..ntex]);
        for ((&a, &b), &c) in tex0.iter().zip(tex1).zip(tex2) {
            let coords = [a, b, c];
            for plane in [0, 1, 2].map(|j| [0, 1, 2].map(|i| coords[i][j] * w[i])) {
                push(plane);
            }
        }
        self.out.records.extend(z.map(f32::to_bits));
        for i in 0..3 {
            let mut f = [0f32; VERTEX_FLOATS];
            // The rasterizer covers a pixel by its point 9/16 in from the
            // corner; the host samples at 8/16: moved 1/16 up and left.
            f[0] = (xs[i] + 8) as f32 / 16.0 / 2048.0;
            f[1] = -((ys[i] + 8) as f32 / 16.0) / 2048.0;
            f[2] = (v[i].screen[2] / 16_777_215.0).clamp(0.0, 1.0);
            f[LOC_OFFSETS[12] as usize] = tri;
            self.out.vertices.extend_from_slice(&f);
        }
    }

    fn process_triangle(&mut self, t: [&Vert; 3]) {
        let vs = [*t[0], *t[1], *t[2]];
        if clip::rejected(&vs) {
            return;
        }
        let [a, b, c] = vs.map(|v| v.proj);
        let n = (a[0] * c[3] - c[0] * a[3]) * b[1]
            + (c[0] * a[1] - a[0] * c[1]) * b[3]
            + (c[1] * a[3] - a[1] * c[3]) * b[0];
        let mut back = n <= 0.0;
        if self.vp[1] > 0.0 {
            back = !back;
        }
        let cull = self.st.bp[0] >> 14 & 3;
        let ordered = if back { [vs[0], vs[2], vs[1]] } else { vs };
        if (!back && cull & 1 != 0) || (back && cull & 2 != 0) {
            let s = ordered.map(|v| self.divide(&v));
            self.triangle(s.each_ref(), true);
            return;
        }
        let no_detect = self.st.xf(0x1005) & 1 != 0;
        for tri in clip::triangle(&ordered, no_detect) {
            let s = tri.map(|v| self.divide(&v));
            self.triangle([&s[0], &s[1], &s[2]], false);
        }
    }

    /// Texture coordinate offsets of lines and points (the eighths, BP
    /// 0x22's three-bit fields).
    fn tex_offset(sel: u32) -> f32 {
        [
            0.0,
            1.0 / 16.0,
            1.0 / 8.0,
            1.0 / 4.0,
            1.0 / 2.0,
            1.0,
            1.0,
            1.0,
        ][(sel & 7) as usize]
    }

    fn scale(&self, n: usize, t: bool) -> f32 {
        ((self.st.bp[0x30 + 2 * n + usize::from(t)] & 0xFFFF) + 1) as f32
    }

    fn line_vertex(&self, s: &Sv, px: i32, py: i32, offset: bool) -> Sv {
        let lp = self.st.bp[0x22];
        let hw = (lp & 0xFF) as f32 / 12.0;
        let mut d = *s;
        d.screen[0] = s.screen[0] + px as f32 * hw;
        d.screen[1] = s.screen[1] + py as f32 * hw;
        let off = Self::tex_offset(lp >> 16);
        if offset && off != 0.0 {
            for n in 0..self.c.texgens.len() {
                if self.st.bp[0x30 + 2 * n] >> 18 & 1 != 0 {
                    d.v.tex[n][0] += self.scale(n, false) * off;
                }
            }
        }
        d
    }

    fn process_line(&mut self, a: &Vert, b: &Vert) {
        let Some((a, b)) = clip::line(a, b) else {
            return;
        };
        let (v0, v1) = (self.divide(&a), self.divide(&b));
        let dx = v1.screen[0] - v0.screen[0];
        let dy = v1.screen[1] - v0.screen[1];
        let (mut px, mut py) = (0, 0);
        if dx.abs() > dy.abs() {
            py = if dx > 0.0 { -1 } else { 1 };
        } else {
            px = if dy > 0.0 { 1 } else { -1 };
        }
        let t0 = self.line_vertex(&v0, px, py, false);
        let t1 = self.line_vertex(&v1, px, py, false);
        let t2 = self.line_vertex(&v1, -px, -py, true);
        self.triangle([&t2, &t1, &t0], false);
        let t1 = self.line_vertex(&v0, -px, -py, true);
        self.triangle([&t0, &t1, &t2], false);
    }

    fn point_vertex(&self, s: &Sv, px: bool, py: bool) -> Sv {
        let lp = self.st.bp[0x22];
        let r = (lp >> 8 & 0xFF) as f32 / 12.0;
        let mut d = *s;
        d.screen[0] = s.screen[0] + if px { 1.0 } else { -1.0 } * r;
        d.screen[1] = s.screen[1] + if py { 1.0 } else { -1.0 } * r;
        let off = Self::tex_offset(lp >> 19);
        if off != 0.0 {
            for n in 0..self.c.texgens.len() {
                if self.st.bp[0x30 + 2 * n] >> 19 & 1 != 0 {
                    if px {
                        d.v.tex[n][0] += self.scale(n, false) * off;
                    }
                    if py {
                        d.v.tex[n][1] += self.scale(n, true) * off;
                    }
                }
            }
        }
        d
    }

    fn process_point(&mut self, v: &Vert) {
        // The oracle does not clip points.
        let c = self.divide(v);
        let ll = self.point_vertex(&c, false, false);
        let lr = self.point_vertex(&c, true, false);
        let ur = self.point_vertex(&c, true, true);
        let ul = self.point_vertex(&c, false, true);
        self.triangle([&ll, &ul, &lr], false);
        self.triangle([&ur, &lr, &ul], false);
    }
}

/// Sets up a draw of `prim` with configuration `c` and the unpacked
/// vertices `raw` ([`crate::vertex::RAW_FLOATS`] floats each).
pub fn setup(st: &State, c: &Config, prim: Primitive, raw: &[f32]) -> Result<Setup, Unsupported> {
    setup_with_depth(st, c, prim, raw, &mut DepthPlane::default())
}

pub(crate) fn setup_with_depth(
    st: &State,
    c: &Config,
    prim: Primitive,
    raw: &[f32],
    depth: &mut DepthPlane,
) -> Result<Setup, Unsupported> {
    xf::check(c)?;
    let inputs = raw.as_chunks::<{ crate::vertex::RAW_FLOATS }>().0;
    // A common outside plane rejects every triangle before even a culled
    // triangle can update the depth plane. Points bypass clipping entirely.
    if matches!(
        prim,
        Primitive::Quads | Primitive::Triangles | Primitive::TriangleStrip | Primitive::TriangleFan
    ) {
        let mut common = u32::MAX;
        for v in inputs {
            common &= clip::projection_mask(xf::project(st, c, v).0);
            if common == 0 {
                break;
            }
        }
        if common != 0 {
            return Ok(Setup::default());
        }
    }
    let vs: Vec<Vert> = inputs.iter().map(|r| xf::transform(st, c, r)).collect();
    let f = |a: u16| f32::from_bits(st.xf(a));
    let off = st.bp[0x59];
    let s = scissor(st);
    let mut cx = Ctx {
        depth,
        st,
        c,
        vp: [
            f(0x101A),
            f(0x101B),
            f(0x101C),
            f(0x101D),
            f(0x101E),
            f(0x101F),
        ],
        off: ((off & 0x3FF) as i32 * 2, (off >> 10 & 0x3FF) as i32 * 2),
        scissor: s.map(|x| x as i32),
        out: Setup::default(),
    };
    let n = vs.len();
    match prim {
        Primitive::Quads => {
            // GX emits the first triangle as soon as vertex 2 arrives.
            let (quads, tail) = vs.as_chunks::<4>();
            for q in quads {
                cx.process_triangle([&q[0], &q[1], &q[2]]);
                cx.process_triangle([&q[0], &q[2], &q[3]]);
            }
            if let [a, b, c] = tail {
                cx.process_triangle([a, b, c]);
            }
        }
        Primitive::Triangles => {
            for t in vs.as_chunks::<3>().0 {
                cx.process_triangle([&t[0], &t[1], &t[2]]);
            }
        }
        Primitive::TriangleStrip => {
            for k in 0..n.saturating_sub(2) {
                if k % 2 == 0 {
                    cx.process_triangle([&vs[k], &vs[k + 1], &vs[k + 2]]);
                } else {
                    cx.process_triangle([&vs[k], &vs[k + 2], &vs[k + 1]]);
                }
            }
        }
        Primitive::TriangleFan => {
            for i in 2..n {
                cx.process_triangle([&vs[0], &vs[i - 1], &vs[i]]);
            }
        }
        Primitive::Lines => {
            for l in vs.as_chunks::<2>().0 {
                cx.process_line(&l[0], &l[1]);
            }
        }
        Primitive::LineStrip => {
            for i in 1..n {
                cx.process_line(&vs[i - 1], &vs[i]);
            }
        }
        Primitive::Points => {
            for v in &vs {
                cx.process_point(v);
            }
        }
    }
    Ok(cx.out)
}

/// The value of plane `p` of triangle record `rec` at pixel (x, y), as the
/// rasterizer computes it (Rasterizer.cpp:90-95): the reference the
/// fragment program must equal.
pub fn plane_at(rec: &[u32], p: usize, x: i32, y: i32) -> f32 {
    let (x0, y0) = (rec[0] as i32, rec[1] as i32);
    let (xo, yo) = (f32::from_bits(rec[2]), f32::from_bits(rec[3]));
    let f = |k: usize| f32::from_bits(rec[4 + 3 * p + k]);
    let dx = xo + (x - x0) as f32;
    let dy = yo + (y - y0) as f32;
    f(0) + f(1) * dx + f(2) * dy
}

/// The 24-bit depth at (x, y): the plane clamped and truncated
/// (Rasterizer.cpp:153).
pub fn z_at(c: &Config, rec: &[u32], x: i32, y: i32) -> u32 {
    plane_at(rec, z_plane(c), x, y).clamp(0.0, 16_777_215.0) as u32
}

/// The 8-bit colour of channel `k` at (x, y): the plane truncated.
pub fn color_at(rec: &[u32], k: usize, x: i32, y: i32) -> [u8; 4] {
    core::array::from_fn(|comp| plane_at(rec, color_plane(k, comp), x, y).clamp(0.0, 255.0) as u8)
}

/// Texture coordinate `n` (s, t in texels) at (x, y), perspective-correct
/// (Rasterizer.cpp:269-281).
pub fn tex_at(c: &Config, rec: &[u32], n: usize, x: i32, y: i32) -> [f32; 2] {
    let inv_w = 1.0 / plane_at(rec, 0, x, y);
    let q = plane_at(rec, tex_plane(c, n, 2), x, y) * inv_w;
    let proj = if q != 0.0 { inv_w / q } else { inv_w };
    [
        plane_at(rec, tex_plane(c, n, 0), x, y) * proj,
        plane_at(rec, tex_plane(c, n, 1), x, y) * proj,
    ]
}
