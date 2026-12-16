//! The clipper: triangles and lines cut against the clip volume in clip
//! space, the vertices it makes taking their attributes by interpolation
//! between the two ends of the cut edge.
//!
//! Rules (Dolphin's software renderer, the oracle; facts from
//! Source/Core/VideoBackends/Software/Clipper.cpp and NativeVertexFormat.h,
//! no code taken):
//! - a vertex is outside a plane by its clip mask (Clipper.cpp:76-100):
//!   x > w, x < -w, y > w, y < -w, w * z > 0 (beyond the far side) and
//!   z < -w (in front of the near plane);
//! - a triangle every vertex of which is outside one plane is dropped;
//!   one whose vertices are outside any plane is cut, plane by plane in
//!   that order, Sutherland-Hodgman style (:113-160, :189-237), the far
//!   bit cutting at w = 0; a polygon left with under three vertices is
//!   dropped; the rest is drawn as the fan (0, j - 1, j);
//! - XF 0x1005 bit 0 (clip detection off) skips the cut when every w is
//!   at least 0 (:353-362);
//! - a new vertex at `t` from `a` to `b` (Lerp, NativeVertexFormat.h):
//!   the position `a + (b - a) t` per component in float; each 8-bit
//!   colour component `std::lerp(a, b, t)` in double, truncated to 8 bits;
//!   the texture coordinates `std::lerp` in float. Linear in clip space,
//!   so the new vertex has the perspective-correct value at its point.
//! - lines cut against the same planes (the far one at z = w) by moving
//!   their ends (:162-187, :239-286).

use alloc::vec;
use alloc::vec::Vec;

use crate::xf::Vert;

const POS_X: u32 = 0x01;
const NEG_X: u32 = 0x02;
const POS_Y: u32 = 0x04;
const NEG_Y: u32 = 0x08;
const POS_Z: u32 = 0x10;
const NEG_Z: u32 = 0x20;

/// The planes a vertex is outside of.
pub fn mask(v: &Vert) -> u32 {
    projection_mask(v.proj)
}

pub(crate) fn projection_mask([x, y, z, w]: [f32; 4]) -> u32 {
    let mut m = 0;
    if w - x < 0.0 {
        m |= POS_X;
    }
    if x + w < 0.0 {
        m |= NEG_X;
    }
    if w - y < 0.0 {
        m |= POS_Y;
    }
    if y + w < 0.0 {
        m |= NEG_Y;
    }
    if w * z > 0.0 {
        m |= POS_Z;
    }
    if z + w < 0.0 {
        m |= NEG_Z;
    }
    m
}

/// `std::lerp` (libstdc++'s, which the oracle is built with): exact at
/// both ends and monotonic. `T` is f32 or f64.
macro_rules! std_lerp {
    ($name:ident, $t:ty) => {
        fn $name(a: $t, b: $t, t: $t) -> $t {
            if (a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0) {
                return t * b + (1.0 - t) * a;
            }
            if t == 1.0 {
                return b;
            }
            let x = a + t * (b - a);
            if (t > 1.0) == (b > a) {
                if b < x { x } else { b }
            } else if b > x {
                x
            } else {
                b
            }
        }
    };
}
std_lerp!(lerp_f32, f32);
std_lerp!(lerp_f64, f64);

/// The vertex at `t` from `a` to `b`.
pub fn lerp(t: f32, a: &Vert, b: &Vert) -> Vert {
    let mut v = Vert::default();
    for k in 0..4 {
        v.proj[k] = a.proj[k] + (b.proj[k] - a.proj[k]) * t;
    }
    for c in 0..2 {
        for k in 0..4 {
            let x = lerp_f64(
                f64::from(a.color[c][k]),
                f64::from(b.color[c][k]),
                f64::from(t),
            );
            v.color[c][k] = x as u8;
        }
    }
    for n in 0..8 {
        for k in 0..3 {
            v.tex[n][k] = lerp_f32(a.tex[n][k], b.tex[n][k], t);
        }
    }
    v
}

/// x A + y B + z C + w D, left to right.
fn dot(v: &Vert, p: [f32; 4]) -> f32 {
    v.proj[0] * p[0] + v.proj[1] * p[1] + v.proj[2] * p[2] + v.proj[3] * p[3]
}

/// Whether a triangle lies wholly outside one plane.
pub fn rejected(vs: &[Vert; 3]) -> bool {
    mask(&vs[0]) & mask(&vs[1]) & mask(&vs[2]) != 0
}

/// The triangles the clipper makes of `vs` (already ordered front-facing
/// for the rasterizer); `no_detect` is XF 0x1005 bit 0.
pub fn triangle(vs: &[Vert; 3], no_detect: bool) -> Vec<[Vert; 3]> {
    let m = mask(&vs[0]) | mask(&vs[1]) | mask(&vs[2]);
    let skip = no_detect && vs.iter().all(|v| v.proj[3] >= 0.0);
    if m == 0 || skip {
        return vec![*vs];
    }
    let mut verts: Vec<Vert> = vs.to_vec();
    let mut poly: Vec<usize> = vec![0, 1, 2];
    let planes: [(u32, [f32; 4]); 6] = [
        (POS_X, [-1.0, 0.0, 0.0, 1.0]),
        (NEG_X, [1.0, 0.0, 0.0, 1.0]),
        (POS_Y, [0.0, -1.0, 0.0, 1.0]),
        (NEG_Y, [0.0, 1.0, 0.0, 1.0]),
        (POS_Z, [0.0, 0.0, 0.0, 1.0]),
        (NEG_Z, [0.0, 0.0, 1.0, 1.0]),
    ];
    for (bit, p) in planes {
        if m & bit == 0 {
            continue;
        }
        let mut out = Vec::new();
        let mut prev = poly[0];
        let mut dp_prev = dot(&verts[prev], p);
        for j in 1..=poly.len() {
            let idx = poly[j % poly.len()];
            let dp = dot(&verts[idx], p);
            if dp_prev >= 0.0 {
                out.push(prev);
            }
            let differ = (dp <= 0.0 && dp_prev > 0.0) || (dp > 0.0 && dp_prev <= 0.0);
            if differ {
                let v = if dp < 0.0 {
                    lerp(dp / (dp - dp_prev), &verts[idx], &verts[prev])
                } else {
                    lerp(dp_prev / (dp_prev - dp), &verts[prev], &verts[idx])
                };
                verts.push(v);
                out.push(verts.len() - 1);
            }
            prev = idx;
            dp_prev = dp;
        }
        if out.len() < 3 {
            return Vec::new();
        }
        poly = out;
    }
    (2..poly.len())
        .map(|j| [verts[poly[0]], verts[poly[j - 1]], verts[poly[j]]])
        .collect()
}

/// The line `a`-`b` cut to the clip volume, or none when it lies outside.
pub fn line(a: &Vert, b: &Vert) -> Option<(Vert, Vert)> {
    let (ma, mb) = (mask(a), mask(b));
    if ma | mb == 0 {
        return Some((*a, *b));
    }
    let planes: [(u32, [f32; 4]); 6] = [
        (POS_X, [-1.0, 0.0, 0.0, 1.0]),
        (NEG_X, [1.0, 0.0, 0.0, 1.0]),
        (POS_Y, [0.0, -1.0, 0.0, 1.0]),
        (NEG_Y, [0.0, 1.0, 0.0, 1.0]),
        (POS_Z, [0.0, 0.0, -1.0, 1.0]),
        (NEG_Z, [0.0, 0.0, 1.0, 1.0]),
    ];
    let (mut t0, mut t1) = (0f32, 0f32);
    for (bit, p) in planes {
        if (ma | mb) & bit == 0 {
            continue;
        }
        let (d0, d1) = (dot(a, p), dot(b, p));
        match (d0 < 0.0, d1 < 0.0) {
            (true, true) => return None,
            (_, true) => t1 = t1.max(d1 / (d1 - d0)),
            (true, false) => t0 = t0.max(d0 / (d0 - d1)),
            _ => {}
        }
    }
    let na = if ma != 0 { lerp(t0, a, b) } else { *a };
    let nb = if mb != 0 { lerp(t1, b, a) } else { *b };
    Some((na, nb))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(proj: [f32; 4], c: u8, s: f32) -> Vert {
        let mut v = Vert {
            proj,
            ..Vert::default()
        };
        v.color[0] = [c; 4];
        v.tex[0] = [s, 0.0, 1.0];
        v
    }

    #[test]
    fn a_triangle_inside_is_kept_and_one_outside_a_plane_dropped() {
        let t = [
            v([0.0, 0.0, -0.5, 1.0], 0, 0.0),
            v([0.5, 0.0, -0.5, 1.0], 0, 0.0),
            v([0.0, 0.5, -0.5, 1.0], 0, 0.0),
        ];
        assert_eq!(triangle(&t, false), vec![t]);
        let out = t.map(|mut x| {
            x.proj[0] += 3.0;
            x
        });
        assert!(rejected(&out));
    }

    #[test]
    fn the_near_plane_makes_vertices_with_clip_space_colours_truncated() {
        // Vertex a is in front of the near plane (z + w = -2); b and c are
        // inside (2 and 0.5). The polygon left is (a-b cut, b, c, c-a cut),
        // drawn as the fan (0, 1, 2), (0, 2, 3).
        let a = v([0.0, 0.0, -3.0, 1.0], 0, 0.0);
        let b = v([0.0, 1.0, -1.0, 3.0], 255, 8.0);
        let c = v([1.0, 0.0, -0.5, 1.0], 37, 4.0);
        let tris = triangle(&[a, b, c], false);
        assert_eq!(tris.len(), 2);
        let (cut_ab, cut_ca) = (tris[0][0], tris[1][2]);
        assert_eq!(tris[0][1], b);
        assert_eq!(tris[0][2], c);
        assert_eq!(tris[1][0], cut_ab);
        // On the plane, at t = 0.5 from a to b and 0.8 from a to c.
        assert_eq!(cut_ab.proj[2] + cut_ab.proj[3], 0.0);
        assert_eq!(cut_ab.proj[3], 2.0);
        // Colours: the clip-space lerp, truncated: 127.5 -> 127 and
        // 0.8 * 37 = 29.6 -> 29.
        assert_eq!(cut_ab.color[0], [127; 4]);
        assert_eq!(cut_ca.color[0], [29; 4]);
        // Texture coordinates lerp in float.
        assert_eq!(cut_ca.tex[0][0], 0.8f32 * 4.0);
        assert_eq!(cut_ab.tex[0][0], 4.0);
    }

    #[test]
    fn colour_lerp_is_std_lerp_in_double_then_truncated() {
        let a = v([0.0; 4], 10, 0.0);
        let b = v([0.0; 4], 200, 0.0);
        // 10 + 0.3 * 190 = 67.0000001 in double from t = 0.3f.
        let m = lerp(0.3, &a, &b);
        assert_eq!(m.color[0][0], (10.0 + 0.3f32 as f64 * 190.0) as u8);
        assert_eq!(lerp(1.0, &a, &b).color[0][0], 200);
        assert_eq!(lerp(0.0, &a, &b).color[0][0], 10);
    }

    #[test]
    fn a_line_crossing_the_near_plane_moves_its_outside_end() {
        let a = v([0.0, 0.0, -3.0, 1.0], 0, 0.0);
        let b = v([0.0, 0.0, -1.0, 3.0], 201, 0.0);
        let (na, nb) = line(&a, &b).expect("partly inside");
        assert_eq!(nb, b);
        assert_eq!(na.proj[2] + na.proj[3], 0.0);
        assert_eq!(na.color[0][0], 100, "100.5 truncates");
        let behind = v([0.0, 0.0, -5.0, 1.0], 0, 0.0);
        assert!(line(&a, &behind).is_none());
    }
}
