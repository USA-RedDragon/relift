//! The transform unit (XF) on the CPU: one vertex's clip-space position,
//! its two lit colours as 8-bit integers and its texture coordinates, from
//! the vertex as [`vertex::unpack`] gives it and the XF registers.
//!
//! The arithmetic follows the hardware's rules as Dolphin's software
//! renderer (the oracle) models them, step for step in single precision so
//! the rasterizer's planes start from the same values (facts from
//! Source/Core/VideoBackends/Software/TransformUnit.cpp; no code taken):
//! - positions: the 3x4 position matrix, then the projection; a
//!   perspective z is scaled by `1 - 1e-7` (TransformUnit.cpp:64-79);
//! - the normal: the 3x3 normal matrix of the position matrix index (low
//!   five bits), normalized (:97-110);
//! - lighting per channel: ambient plus each enabled light's 8-bit colour
//!   times its attenuation and diffuse term, in float; each sum truncated
//!   and clamped to 0..255; out = (mat * (l + (l >> 7))) >> 8 (:216-401);
//! - texture coordinates: the source row (the untransformed position,
//!   normal or texture coordinate; NaN reads 1) times the texture matrix,
//!   the post matrix when dual transforms are on, q = 0 halves and clamps
//!   s and t, then s and t times the texel scale registers (:112-192,
//!   :403-450).
//!
//! [`vertex::unpack`]: crate::vertex::unpack

use alloc::format;

use crate::config::{Channel, Config, Unsupported};
use crate::shader::LOC_OFFSETS;
use crate::state::State;
use crate::vertex::{BINORMAL, TANGENT, TEX_MATRICES};

/// One transformed vertex.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vert {
    /// The projected (clip-space) position x, y, z, w.
    pub proj: [f32; 4],
    /// Channels 0 and 1: R, G, B, A.
    pub color: [[u8; 4]; 2],
    /// The texture coordinates s, t, q; s and t in texels (scaled by
    /// SU_SSIZE and SU_TSIZE).
    pub tex: [[f32; 3]; 8],
}

type V3 = [f32; 3];

fn dot(a: V3, b: V3) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

fn div(a: V3, s: f32) -> V3 {
    [a[0] / s, a[1] / s, a[2] / s]
}

/// `v` over its length (a zero vector gives NaNs, as the oracle's does).
fn normalized(v: V3) -> V3 {
    div(v, libm::sqrtf(dot(v, v)))
}

fn max0(x: f32) -> f32 {
    // std::max(0.0f, x): x when 0 < x, else 0 (NaN gives 0).
    if 0.0 < x { x } else { 0.0 }
}

/// n / d, with d = 0 giving 1 for a positive n and 0 otherwise.
fn safe_div(n: f32, d: f32) -> f32 {
    if d == 0.0 {
        if n > 0.0 { 1.0 } else { 0.0 }
    } else {
        n / d
    }
}

/// The XF word at `a` as a float.
fn xf_f(st: &State, a: u16) -> f32 {
    f32::from_bits(st.xf(a))
}

/// Row `r` of the matrix at XF `base` with `cols` floats a row, times
/// (x, y, z[, w]) as `m0 x + m1 y + m2 z [+ m3]`, left to right.
fn row(st: &State, base: u16, cols: u16, r: u16, v: &[f32]) -> f32 {
    let m = |k: u16| xf_f(st, base + cols * r + k);
    let mut acc = m(0) * v[0];
    for (k, x) in v.iter().enumerate().skip(1) {
        acc += m(k as u16) * x;
    }
    if cols == 4 && v.len() == 3 {
        acc += m(3);
    }
    acc
}

/// The four bytes of an RGBA8 register word, R first.
fn rgba(w: u32) -> [u8; 4] {
    [(w >> 24) as u8, (w >> 16) as u8, (w >> 8) as u8, w as u8]
}

/// A vertex colour float of `vertex::unpack` (an 8-bit value over 255)
/// back to its byte.
fn byte(x: f32) -> u8 {
    (x * 255.0 + 0.5) as u8
}

/// Checks the texture-coordinate sources once per draw. The vertex loader
/// supplies a latched normal when the descriptor omits it.
pub fn check(c: &Config) -> Result<(), Unsupported> {
    for (t, tg) in c.texgens.iter().enumerate() {
        if tg.kind == 1 {
            continue;
        }
        if tg.kind == 0 {
            match tg.source {
                0 | 1 | 3..=12 => {}
                s => return Err(Unsupported(format!("texgen {t} source {s}"))),
            }
        } else if usize::from(tg.kind - 2) >= c.channels.len() {
            return Err(Unsupported(format!(
                "texgen {t} from the absent colour channel"
            )));
        }
    }
    Ok(())
}

/// One light's contribution: its attenuation and the light direction the
/// diffuse term reads (TransformUnit.cpp:216-262).
fn attenuation(st: &State, base: u16, ldir: V3, normal: V3, ch: &Channel) -> (f32, V3) {
    let v3 = |o: u16| {
        [
            xf_f(st, base + o),
            xf_f(st, base + o + 1),
            xf_f(st, base + o + 2),
        ]
    };
    match ch.attn {
        // Specular.
        1 => {
            let l = normalized(ldir);
            let dir = v3(13);
            let a = if dot(l, normal) >= 0.0 {
                max0(dot(dir, normal))
            } else {
                0.0
            };
            let len = [1.0, a, a * a];
            let cos = v3(4);
            let dist = if ch.diffuse != 0 {
                normalized(v3(7))
            } else {
                v3(7)
            };
            (safe_div(max0(dot(len, cos)), dot(len, dist)), l)
        }
        // Spotlight and distance.
        2 => {
            let dist2 = dot(ldir, ldir);
            let dist = libm::sqrtf(dist2);
            let l = div(ldir, dist);
            let a = max0(dot(l, v3(13)));
            let (c, d) = (v3(4), v3(7));
            let cos_att = c[0] + c[1] * a + c[2] * a * a;
            let dist_att = d[0] + d[1] * dist + d[2] * dist2;
            (safe_div(max0(cos_att), dist_att), l)
        }
        // None (or directional, the same).
        _ => {
            let l = normalized(ldir);
            (1.0, if l == [0.0; 3] { normal } else { l })
        }
    }
}

/// Channel `k`'s colour (R, G, B) or alpha (A) part, lit or not
/// (TransformUnit.cpp:316-401). Specialize the lane set so the inner
/// loop has fixed indices and no colour/alpha branch per contribution.
fn channel<const ALPHA: bool>(
    st: &State,
    k: usize,
    ch: &Channel,
    vcol: [u8; 4],
    mv: V3,
    normal: V3,
) -> [u8; 4] {
    let mat = if ch.mat_vertex {
        vcol
    } else {
        rgba(st.xf(0x100C + k as u16))
    };
    if !ch.lit {
        return mat;
    }
    let amb = if ch.amb_vertex {
        vcol
    } else {
        rgba(st.xf(0x100A + k as u16))
    };
    let lanes: &[usize] = if ALPHA { &[3] } else { &[0, 1, 2] };
    let mut sum = [0f32; 4];
    for &l in lanes {
        sum[l] = f32::from(amb[l]);
    }
    for n in 0..8u16 {
        if ch.lights >> n & 1 == 0 {
            continue;
        }
        let base = 0x600 + 16 * n;
        let lc = rgba(st.xf(base + 3));
        let pos = [
            xf_f(st, base + 10),
            xf_f(st, base + 11),
            xf_f(st, base + 12),
        ];
        let (attn, l) = attenuation(st, base, sub(pos, mv), normal, ch);
        let dif = dot(l, normal);
        let d = match ch.diffuse {
            0 => None,
            1 => Some(dif),
            _ => Some(max0(dif)),
        };
        for &c in lanes {
            let col = f32::from(lc[c]);
            sum[c] += match (ALPHA, d) {
                (_, None) => col * attn,
                // Colour: colour * (attn * diffuse); alpha: (colour *
                // attn) * diffuse (TransformUnit.cpp:279, :305).
                (false, Some(d)) => col * (attn * d),
                (true, Some(d)) => col * attn * d,
            };
        }
    }
    let mut out = mat;
    for &c in lanes {
        // (int) truncates toward zero; NaN and out-of-range saturate in
        // Rust where C++ is undefined: clamp to 0..255 either way.
        let l = (sum[c] as i32).clamp(0, 255);
        out[c] = ((i32::from(mat[c]) * (l + (l >> 7))) >> 8) as u8;
    }
    out
}

/// Project without reading normals, colours or texture coordinates.
pub(crate) fn project(st: &State, c: &Config, raw: &[f32]) -> ([f32; 4], V3, u16) {
    let vcd = c.vcd[0];
    let at = |loc: usize| LOC_OFFSETS[loc] as usize;
    let pos = [raw[0], raw[1], raw[2]];
    let idx = if vcd & 1 != 0 {
        raw[at(12)] as u16 & 0x3F
    } else {
        (st.xf(0x1018) & 0x3F) as u16
    };
    let mv = [0, 1, 2].map(|r| row(st, 4 * idx, 4, r, &pos));
    let p = |k: u16| xf_f(st, 0x1020 + k);
    let proj = if st.xf(0x1026) & 1 != 0 {
        [
            p(0) * mv[0] + p(1),
            p(2) * mv[1] + p(3),
            p(4) * mv[2] + p(5),
            1.0,
        ]
    } else {
        [
            p(0) * mv[0] + p(1) * mv[2],
            p(2) * mv[1] + p(3) * mv[2],
            (p(4) * mv[2] + p(5)) * (1.0f32 - 1e-7f32),
            -mv[2],
        ]
    };
    (proj, mv, idx)
}

/// Transforms the vertex `raw` ([`crate::vertex::RAW_FLOATS`] floats
/// from `vertex::unpack`) of a draw of configuration `c` (checked with
/// [`check`]).
pub fn transform(st: &State, c: &Config, raw: &[f32]) -> Vert {
    let vcd = c.vcd[0];
    let at = |loc: usize| LOC_OFFSETS[loc] as usize;
    let pos = [raw[0], raw[1], raw[2]];
    let (proj, mv, idx) = project(st, c, raw);
    #[cfg(test)]
    SHADED.set(SHADED.get() + 1);
    let vector = |off: usize| [raw[off], raw[off + 1], raw[off + 2]];
    let raw_normal = vector(at(1));
    let transform_vector = |v: V3| {
        let nb = 0x400 + 3 * (idx & 31);
        [0, 1, 2].map(|r| row(st, nb, 3, r, &v))
    };
    let normal = normalized(transform_vector(raw_normal));
    let mut color = [[0u8; 4]; 2];
    for (k, (col, alp)) in c.channels.iter().enumerate() {
        // A colour the vertex descriptor leaves out reads as opaque white.
        let vcol = if vcd >> (13 + 2 * k) & 3 == 0 {
            [255; 4]
        } else {
            let o = at(2 + k);
            [0, 1, 2, 3].map(|i| byte(raw[o + i]))
        };
        let rgb = channel::<false>(st, k, col, vcol, mv, normal);
        let a = channel::<true>(st, k, alp, vcol, mv, normal);
        color[k] = [rgb[0], rgb[1], rgb[2], a[3]];
    }
    let mut tex = [[0f32; 3]; 8];
    for (t, tg) in c.texgens.iter().enumerate() {
        tex[t] = if tg.kind == 1 {
            // Only the lighting normal is normalized. The normal matrix
            // scale sets the emboss strength (TransformUnit.cpp:104-110).
            let light = 0x60A + 16 * u16::from(tg.emboss_light);
            let dir = normalized(sub([0, 1, 2].map(|i| xf_f(st, light + i)), mv));
            let [s, t, q] = tex[usize::from(tg.source)];
            [
                s + dot(dir, transform_vector(vector(BINORMAL))),
                t + dot(dir, transform_vector(vector(TANGENT))),
                q,
            ]
        } else if tg.kind >= 2 {
            let col = color[usize::from(tg.kind - 2)];
            [f32::from(col[0]) / 255.0, f32::from(col[1]) / 255.0, 1.0]
        } else {
            let src = match tg.source {
                0 => pos,
                1 => raw_normal,
                // An omitted texcoord leaves the default (0, 0, 1, 1)
                // input intact; the matrix and post-transform still apply.
                s @ 5..=12 if c.vcd[1] >> (2 * (s - 5)) & 3 == 0 => [0.0, 0.0, 1.0],
                s @ 5..=12 => {
                    let o = at(4 + usize::from(s - 5));
                    [raw[o], raw[o + 1], 1.0]
                }
                3 => vector(BINORMAL),
                4 => vector(TANGENT),
                _ => [0.0; 3],
            }
            .map(|x| if x.is_nan() { 1.0 } else { x });
            let matrix = if vcd & (2 << t) != 0 {
                raw[TEX_MATRICES + t] as u16
            } else if t < 4 {
                (st.xf(0x1018) >> (6 + 6 * t) & 0x3F) as u16
            } else {
                (st.xf(0x1019) >> (6 * (t - 4)) & 0x3F) as u16
            };
            let mb = 4 * matrix;
            // AB11 reads (A, B, 1): m2 * 1 is m2.
            let src = if tg.abc1 { src } else { [src[0], src[1], 1.0] };
            let s = row(st, mb, 4, 0, &src);
            let tt = row(st, mb, 4, 1, &src);
            let q = if tg.stq { row(st, mb, 4, 2, &src) } else { 1.0 };
            let mut o = [s, tt, q];
            // The dual transform and the q = 0 rule belong to regular
            // texgens only.
            if let Some(pi) = tg.post {
                let v = if tg.normalize { normalized(o) } else { o };
                let base = 0x500 + 4 * u16::from(pi);
                o = [0, 1, 2].map(|r| row(st, base, 4, r, &v));
            }
            if o[2] == 0.0 {
                o[0] = (o[0] / 2.0).clamp(-1.0, 1.0);
                o[1] = (o[1] / 2.0).clamp(-1.0, 1.0);
            }
            o
        };
    }
    // Emboss reads the prior STQ before either generator's texel scale.
    for (t, o) in tex.iter_mut().take(c.texgens.len()).enumerate() {
        let scale = |r: usize| ((st.bp[r] & 0xFFFF) + 1) as f32;
        o[0] *= scale(0x30 + 2 * t);
        o[1] *= scale(0x31 + 2 * t);
    }
    Vert { proj, color, tex }
}

#[cfg(test)]
thread_local! { static SHADED: std::cell::Cell<usize> = const { std::cell::Cell::new(0) }; }

#[cfg(test)]
mod tests {
    use super::*;
    use crate::vertex::RAW_FLOATS;

    fn config(ch: Channel) -> Config {
        let unlit = Channel {
            mat_vertex: false,
            lit: false,
            lights: 0,
            amb_vertex: false,
            diffuse: 0,
            attn: 0,
        };
        Config {
            vcd: [1 << 9 | 1 << 11 | 1 << 13, 0],
            vat: [0; 3],
            channels: vec![(ch, unlit)],
            texgens: Vec::new(),
            indirect: Vec::new(),
            stages: Vec::new(),
            swaps: [[0, 1, 2, 3]; 4],
            alpha_test: (7, 7, 0),
            ortho: true,
            z_texture: None,
            fog: None,
            fog_range: false,
        }
    }

    fn state() -> State {
        let mut st = State::default();
        let id = [1.0f32, 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0.];
        st.xf_mem[..12].copy_from_slice(&id.map(f32::to_bits));
        st.xf_mem[0x400..0x409]
            .copy_from_slice(&[1.0f32, 0., 0., 0., 1., 0., 0., 0., 1.].map(f32::to_bits));
        let r = |a: usize| a - 0x1000;
        st.xf_regs[r(0x100C)] = 0xC8DC_B4FF;
        st.xf_regs[r(0x100A)] = 0x281E_14FF;
        for (k, v) in [1.0f32, 0.0, 1.0, 0.0, 1.0, 0.0].iter().enumerate() {
            st.xf_regs[r(0x1020) + k] = v.to_bits();
        }
        st.xf_regs[r(0x1026)] = 1;
        st.xf_mem[0x603] = 0xFFC8_96FF;
        for (k, v) in [0.3f32, 0.4, 2.0].iter().enumerate() {
            st.xf_mem[0x60A + k] = v.to_bits();
        }
        st
    }

    #[test]
    fn shade_only_after_common_plane_rejection() {
        use crate::{Primitive, setup};
        let c = config(Channel {
            mat_vertex: false,
            lit: true,
            lights: 1,
            amb_vertex: false,
            diffuse: 0,
            attn: 0,
        });
        let st = state();
        let mut raw = [0.0; RAW_FLOATS * 3];
        for v in raw.as_chunks_mut::<RAW_FLOATS>().0 {
            v[0] = 2.0;
            v[2] = -0.5;
        }
        let count = |prim, data: &[f32]| {
            SHADED.set(0);
            setup::setup(&st, &c, prim, data).expect("supported draw");
            SHADED.get()
        };
        assert_eq!(count(Primitive::TriangleFan, &raw), 0);
        assert_eq!(count(Primitive::Points, &raw), 3);
        raw[0] = -2.0;
        assert_eq!(count(Primitive::TriangleStrip, &raw), 3);
        raw[0] = 1.0;
        assert_eq!(count(Primitive::Triangles, &raw), 3);
    }

    #[test]
    fn absent_texcoords_still_transform_the_default_row() {
        // Dolphin VertexShaderGen.cpp:650,680-685: (0, 0, 1, 1) before
        // the matrix. Both the third column and translation contribute.
        let mut c = config(Channel {
            mat_vertex: false,
            lit: false,
            lights: 0,
            amb_vertex: false,
            diffuse: 0,
            attn: 0,
        });
        let mut st = state();
        st.xf_mem[..12].copy_from_slice(
            &[1.0f32, 0., 2., 3., 0., 1., 4., 5., 0., 0., 6., 7.].map(f32::to_bits),
        );
        for source in 5..=12 {
            c.texgens = vec![crate::config::TexGen {
                source,
                kind: 0,
                post: None,
                normalize: false,
                stq: true,
                abc1: true,
                emboss_light: 0,
            }];
            check(&c).expect("missing coordinates have a defined input row");
            let mut raw = [0.0; RAW_FLOATS];
            let o = LOC_OFFSETS[4 + usize::from(source - 5)] as usize;
            raw[o..o + 2].copy_from_slice(&[20.0, 30.0]);
            assert_eq!(transform(&st, &c, &raw).tex[0], [5., 9., 13.]);
            c.vcd[1] = 1 << (2 * (source - 5));
            assert_eq!(transform(&st, &c, &raw).tex[0], [25., 39., 13.]);
            c.vcd[1] = 0;
        }
    }

    #[test]
    fn rgb_and_alpha_keep_distinct_light_product_order() {
        let mut st = state();
        st.xf_mem[0x603] = 0x2828_2828;
        st.xf_mem[0x604] = 0.75f32.to_bits();
        st.xf_mem[0x607] = 1.0f32.to_bits();
        st.xf_mem[0x60A..0x60D].copy_from_slice(&[0, 0, 1.0f32.to_bits()]);
        st.xf_regs[0xA] = 0;
        let ch = Channel {
            mat_vertex: true,
            lit: true,
            lights: 1,
            amb_vertex: false,
            diffuse: 1,
            attn: 2,
        };
        // 40 * (0.75 * 0.9) falls just below 27, (40 * 0.75) * 0.9 is 27.
        let n = [0., 0., 0.9];
        let rgb = channel::<false>(&st, 0, &ch, [255; 4], [0.; 3], n);
        let alpha = channel::<true>(&st, 0, &ch, [255; 4], [0.; 3], n);
        assert_eq!(rgb, [25, 25, 25, 255]);
        assert_eq!(alpha, [255, 255, 255, 26]);
    }

    #[test]
    fn lighting_sums_in_float_then_truncates_and_scales_the_material() {
        // Ambient (40, 30, 20) plus light (255, 200, 150) times the clamped
        // diffuse term 2 / sqrt(4.25) = 0.97014: 287.4, 224.03, 165.52,
        // truncated and clamped to 255, 224, 165; then material (200, 220,
        // 180) times (l + (l >> 7)) >> 8: 200, 193, 116.
        let ch = Channel {
            mat_vertex: false,
            lit: true,
            lights: 1,
            amb_vertex: false,
            diffuse: 2,
            attn: 0,
        };
        let c = config(ch);
        check(&c).expect("a normal is present");
        let mut raw = [0f32; RAW_FLOATS];
        raw[3..6].copy_from_slice(&[0.0, 0.0, 1.0]);
        let v = transform(&state(), &c, &raw);
        assert_eq!(v.color[0], [200, 193, 116, 255]);
        assert_eq!(v.proj, [0.0, 0.0, 0.0, 1.0]);
    }

    #[test]
    fn a_missing_vertex_colour_is_white_and_lighting_uses_the_latched_normal() {
        let ch = Channel {
            mat_vertex: true,
            lit: false,
            lights: 0,
            amb_vertex: false,
            diffuse: 0,
            attn: 0,
        };
        let mut c = config(ch);
        c.vcd[0] &= !(3 << 13);
        let v = transform(&state(), &c, &[0.5; RAW_FLOATS]);
        assert_eq!(v.color[0], [255; 4]);
        c.vcd[0] |= 1 << 13;
        let v = transform(&state(), &c, &[0.5; RAW_FLOATS]);
        assert_eq!(v.color[0][..3], [128; 3]);
        let lit = Channel {
            mat_vertex: false,
            lit: true,
            lights: 1,
            diffuse: 1,
            ..ch
        };
        let mut c = config(lit);
        let mut raw = [0.0; RAW_FLOATS];
        raw[5] = 1.0;
        let expected = transform(&state(), &c, &raw).color;
        assert_eq!(expected[0], [200, 193, 116, 255]);
        c.vcd[0] &= !(3 << 11);
        check(&c).expect("a draw can reuse the previous normal");
        assert_eq!(transform(&state(), &c, &raw).color, expected);
    }
}
