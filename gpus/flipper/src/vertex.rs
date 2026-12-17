//! Vertex unpacking: a draw's vertices, in the formats the CP's vertex
//! descriptor (VCD) and attribute table (VAT) give, direct in the stream or
//! read through indexed arrays in guest memory, as [`RAW_FLOATS`] floats
//! each at [`LOC_OFFSETS`]; and quads, strips and fans as triangle lists.
//!
//! Formats from YAGCD and libogc's `gx.h` (zlib), facts only:
//! - VCD low: bit 0 position/normal matrix index, bits 1-8 the texture
//!   matrix indices (a byte each), then two bits per attribute (0 absent,
//!   1 direct, 2 an 8-bit index, 3 a 16-bit index): position 9, normal 11,
//!   colours 13 and 15. VCD high: texture coordinates 0 to 7, two bits each.
//! - Component formats 0 u8, 1 s8, 2 u16, 3 s16, 4 f32, scaled by 2^-frac
//!   for the integer ones; normals have a fixed scale (s8 /64, s16 /16384).
//! - Colour formats 0 RGB565, 1 RGB888, 2 RGB888x, 3 RGBA4444, 4 RGBA6666,
//!   5 RGBA8888.
//! - Array n's base is CP 0xA0 + n and its stride CP 0xB0 + n: position 0,
//!   normal 1, colours 2 and 3, texture coordinates 4 to 11.
//!
//! [`LOC_OFFSETS`]: crate::shader::LOC_OFFSETS

use alloc::vec::Vec;

use crate::shader::LOC_OFFSETS;
use crate::state::{CP_ARRAY_BASE, CP_ARRAY_STRIDE};
use crate::{CP_VAT_A, CP_VAT_B, CP_VAT_C, CP_VCD_HI, CP_VCD_LO, Primitive};

/// CPU-only attributes follow the position matrix index. The rasterizer
/// takes separate setup vertices, not these XF inputs.
pub(crate) const BINORMAL: usize = LOC_OFFSETS[12] as usize + 1;
pub(crate) const TANGENT: usize = BINORMAL + 3;
pub(crate) const TEX_MATRICES: usize = TANGENT + 3;
/// Floats per unpacked XF input vertex.
pub const RAW_FLOATS: usize = TEX_MATRICES + 8;

/// What a draw's expanded vertices make.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Topology {
    /// A triangle list.
    Triangles,
    /// A line list.
    Lines,
    /// A point list.
    Points,
}

/// One attribute's layout in a vertex.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Attr {
    /// 0 absent, 1 direct, 2 8-bit index, 3 16-bit index.
    desc: u32,
    /// Components (position 2/3, normal 3 or 9, texture 1/2).
    comps: u32,
    /// Component format, or the colour format for colours.
    fmt: u32,
    /// Scale applied to integer components.
    scale: f32,
}

/// A vertex format: the layout the CP registers give one format.
#[derive(Clone, Debug, PartialEq)]
pub struct Format {
    /// The position/normal matrix index byte is present.
    pnmtx: bool,
    /// Texture matrix index bytes present (bit n for coordinate n).
    texmtx: u8,
    pos: Attr,
    nrm: Attr,
    /// Three normal indices (NBT with VAT A bit 31) instead of one.
    nrm_idx3: bool,
    col: [Attr; 2],
    tex: [Attr; 8],
}

/// Component sizes by format.
const COMP_BYTES: [usize; 8] = [1, 1, 2, 2, 4, 4, 4, 4];
/// Colour sizes by format.
const COLOR_BYTES: [usize; 8] = [2, 3, 4, 2, 3, 4, 4, 4];

fn frac(bits: u32) -> f32 {
    1.0 / (1u32 << (bits & 31).min(31)) as f32
}

impl Format {
    /// The layout of format `vat` (0 to 7) from the CP registers `cp`.
    pub fn of(cp: &[u32; 256], vat: u8) -> Format {
        let v = usize::from(vat & 7);
        let lo = cp[CP_VCD_LO as usize];
        let hi = cp[CP_VCD_HI as usize];
        let a = cp[CP_VAT_A as usize + v];
        let b = cp[CP_VAT_B as usize + v];
        let c = cp[CP_VAT_C as usize + v];
        let nfmt = a >> 10 & 7;
        let nrm_scale = match nfmt {
            1 => 1.0 / 64.0,
            3 => 1.0 / 16384.0,
            _ => 1.0,
        };
        // (count bit, format, fraction) per texture coordinate.
        let t = [
            (a >> 21 & 1, a >> 22 & 7, a >> 25 & 31),
            (b & 1, b >> 1 & 7, b >> 4 & 31),
            (b >> 9 & 1, b >> 10 & 7, b >> 13 & 31),
            (b >> 18 & 1, b >> 19 & 7, b >> 22 & 31),
            (b >> 27 & 1, b >> 28 & 7, c & 31),
            (c >> 5 & 1, c >> 6 & 7, c >> 9 & 31),
            (c >> 14 & 1, c >> 15 & 7, c >> 18 & 31),
            (c >> 23 & 1, c >> 24 & 7, c >> 27 & 31),
        ];
        let tex = core::array::from_fn(|k| Attr {
            desc: hi >> (2 * k) & 3,
            comps: 1 + t[k].0,
            fmt: t[k].1,
            scale: frac(t[k].2),
        });
        Format {
            pnmtx: lo & 1 != 0,
            texmtx: (lo >> 1 & 0xFF) as u8,
            pos: Attr {
                desc: lo >> 9 & 3,
                comps: 2 + (a & 1),
                fmt: a >> 1 & 7,
                scale: frac(a >> 4 & 31),
            },
            nrm: Attr {
                desc: lo >> 11 & 3,
                comps: if a >> 9 & 1 != 0 { 9 } else { 3 },
                fmt: nfmt,
                scale: nrm_scale,
            },
            nrm_idx3: a >> 9 & 1 != 0 && a >> 31 != 0,
            col: [
                Attr {
                    desc: lo >> 13 & 3,
                    comps: 4,
                    fmt: a >> 14 & 7,
                    scale: 1.0,
                },
                Attr {
                    desc: lo >> 15 & 3,
                    comps: 4,
                    fmt: a >> 18 & 7,
                    scale: 1.0,
                },
            ],
            tex,
        }
    }

    /// Bytes one vertex takes in the stream.
    pub fn size(&self) -> usize {
        let idx = |d: u32| if d == 2 { 1 } else { 2 };
        let attr = |x: &Attr| match x.desc {
            0 => 0,
            1 => x.comps as usize * COMP_BYTES[x.fmt as usize & 7],
            d => idx(d),
        };
        let mut n = usize::from(self.pnmtx) + self.texmtx.count_ones() as usize;
        n += attr(&self.pos);
        n += match self.nrm.desc {
            d @ 2..=3 if self.nrm_idx3 => 3 * idx(d),
            _ => attr(&self.nrm),
        };
        for c in &self.col {
            n += match c.desc {
                0 => 0,
                1 => COLOR_BYTES[c.fmt as usize & 7],
                d => idx(d),
            };
        }
        n += self.tex.iter().map(attr).sum::<usize>();
        n
    }
}

/// One component in format `fmt` at the start of `b`, scaled.
fn comp(b: &[u8], fmt: u32, scale: f32) -> f32 {
    match fmt {
        0 => f32::from(b[0]) * scale,
        1 => f32::from(b[0] as i8) * scale,
        2 => f32::from(u16::from_be_bytes([b[0], b[1]])) * scale,
        3 => f32::from(i16::from_be_bytes([b[0], b[1]])) * scale,
        _ => f32::from_bits(u32::from_be_bytes([b[0], b[1], b[2], b[3]])),
    }
}

/// A colour in format `fmt` as RGBA 0..1: each component widened to 8
/// bits by repeating its top bits below it (5 bits `x << 3 | x >> 2`, 6
/// bits `x << 2 | x >> 4`, 4 bits `x * 17`), as the vertex unit does, then
/// over 255. `x / 31` is not that: 5 gives 41.13, not 41.
fn color(b: &[u8], fmt: u32) -> [f32; 4] {
    let n = |x: u32, bits: u32| {
        let w = x << (8 - bits) | x >> (2 * bits - 8);
        w as f32 / 255.0
    };
    match fmt {
        0 => {
            let v = u32::from(u16::from_be_bytes([b[0], b[1]]));
            [n(v >> 11, 5), n(v >> 5 & 63, 6), n(v & 31, 5), 1.0]
        }
        1 | 2 => [n(b[0].into(), 8), n(b[1].into(), 8), n(b[2].into(), 8), 1.0],
        3 => {
            let v = u32::from(u16::from_be_bytes([b[0], b[1]]));
            [
                n(v >> 12, 4),
                n(v >> 8 & 15, 4),
                n(v >> 4 & 15, 4),
                n(v & 15, 4),
            ]
        }
        4 => {
            let v = u32::from(b[0]) << 16 | u32::from(b[1]) << 8 | u32::from(b[2]);
            [
                n(v >> 18, 6),
                n(v >> 12 & 63, 6),
                n(v >> 6 & 63, 6),
                n(v & 63, 6),
            ]
        }
        _ => [
            n(b[0].into(), 8),
            n(b[1].into(), 8),
            n(b[2].into(), 8),
            n(b[3].into(), 8),
        ],
    }
}

/// The final decoded normal survives descriptor changes. Latch the raw
/// components, not the result of applying the previous draw's matrix.
pub(crate) fn latch_normal(vcd: u32, verts: &mut [f32], latch: &mut [f32; 3]) {
    let at = LOC_OFFSETS[1] as usize;
    let (rows, _) = verts.as_chunks_mut::<RAW_FLOATS>();
    if vcd >> 11 & 3 == 0 {
        for row in rows {
            row[at..at + 3].copy_from_slice(latch);
        }
    } else if let Some(last) = rows.last() {
        latch.copy_from_slice(&last[at..at + 3]);
    }
}

/// Unpacks a draw's vertices: `data` as the stream sent them (`count`
/// vertices of format `vat`), indexed attributes read through `mem`
/// (a physical address and a length to bytes). Returns
/// [`RAW_FLOATS`] floats per vertex, absent attributes zero.
pub fn unpack(
    cp: &[u32; 256],
    vat: u8,
    count: usize,
    data: &[u8],
    mem: &mut dyn FnMut(u32, usize) -> Vec<u8>,
) -> Vec<f32> {
    let mut out = Vec::new();
    unpack_into(&Format::of(cp, vat), cp, count, data, &mut out, |a, n| {
        alloc::borrow::Cow::Owned(mem(a, n))
    });
    out
}

/// Only layout and scratch storage survive the draw. In particular, indexed
/// data and array bases can change even if no format register was written.
#[derive(Default)]
pub(crate) struct Loader {
    formats: [Option<([u32; 5], Format)>; 8],
    scratch: Vec<f32>,
    #[cfg(test)]
    builds: usize,
}

impl Loader {
    pub(crate) fn unpack<R: crate::gpu::Memory + ?Sized>(
        &mut self,
        cp: &[u32; 256],
        vat: u8,
        count: usize,
        data: &[u8],
        ram: &R,
    ) -> &mut [f32] {
        let i = usize::from(vat & 7);
        let key = [
            cp[CP_VCD_LO as usize],
            cp[CP_VCD_HI as usize],
            cp[CP_VAT_A as usize + i],
            cp[CP_VAT_B as usize + i],
            cp[CP_VAT_C as usize + i],
        ];
        let slot = &mut self.formats[i];
        if slot.as_ref().is_none_or(|(old, _)| *old != key) {
            *slot = Some((key, Format::of(cp, vat)));
            #[cfg(test)]
            {
                self.builds += 1;
            }
        }
        let (_, f) = slot.as_ref().expect("format installed");
        unpack_into(f, cp, count, data, &mut self.scratch, |a, n| {
            crate::gpu::view(ram, a, n)
        });
        &mut self.scratch
    }
}

fn unpack_into<'a>(
    f: &Format,
    cp: &[u32; 256],
    count: usize,
    data: &'a [u8],
    out: &mut Vec<f32>,
    mut mem: impl FnMut(u32, usize) -> alloc::borrow::Cow<'a, [u8]>,
) {
    let size = f.size();
    out.clear();
    out.resize(count * RAW_FLOATS, 0.0);
    for (v, o) in out.as_chunks_mut::<RAW_FLOATS>().0.iter_mut().enumerate() {
        let Some(src) = data.get(v * size..(v + 1) * size) else {
            break;
        };
        let mut at = 0;
        if f.pnmtx {
            o[LOC_OFFSETS[12] as usize] = f32::from(src[0]);
            at += 1;
        }
        for t in 0..8 {
            if f.texmtx & (1 << t) != 0 {
                o[TEX_MATRICES + t] = f32::from(src[at] & 0x3F);
                at += 1;
            }
        }
        // The bytes of attribute `x` (array `arr`): inline, or the array
        // element its index names.
        let mut fetch = |x: &Attr,
                         arr: u8,
                         offset: usize,
                         bytes: usize,
                         at: &mut usize|
         -> alloc::borrow::Cow<'a, [u8]> {
            match x.desc {
                1 => {
                    let b = alloc::borrow::Cow::Borrowed(&src[*at..*at + bytes]);
                    *at += bytes;
                    b
                }
                d => {
                    let i = if d == 2 {
                        u32::from(src[*at])
                    } else {
                        u32::from(u16::from_be_bytes([src[*at], src[*at + 1]]))
                    };
                    *at += if d == 2 { 1 } else { 2 };
                    let base = cp[usize::from(CP_ARRAY_BASE + arr)];
                    let stride = cp[usize::from(CP_ARRAY_STRIDE + arr)];
                    mem(
                        base.wrapping_add(i.wrapping_mul(stride))
                            .wrapping_add(offset as u32),
                        bytes,
                    )
                }
            }
        };
        let cb = |x: &Attr| x.comps as usize * COMP_BYTES[x.fmt as usize & 7];
        if f.pos.desc != 0 {
            let b = fetch(&f.pos, 0, 0, cb(&f.pos), &mut at);
            let w = COMP_BYTES[f.pos.fmt as usize & 7];
            for k in 0..f.pos.comps as usize {
                o[k] = comp(&b[k * w..], f.pos.fmt, f.pos.scale);
            }
        }
        if f.nrm.desc != 0 {
            let w = COMP_BYTES[f.nrm.fmt as usize & 7];
            let slots = [LOC_OFFSETS[1] as usize, BINORMAL, TANGENT];
            let decode = |dst: &mut [f32], b: &[u8]| {
                for (out, component) in dst.iter_mut().zip(b.chunks_exact(w)) {
                    *out = comp(component, f.nrm.fmt, f.nrm.scale);
                }
            };
            if f.nrm_idx3 && f.nrm.desc >= 2 {
                // NBT3 selects a record per vector, not the first vector
                // in each record (VertexLoader_Normal.cpp:73-96).
                for (i, off) in slots.into_iter().enumerate() {
                    let b = fetch(&f.nrm, 1, i * 3 * w, 3 * w, &mut at);
                    decode(&mut o[off..off + 3], &b);
                }
            } else {
                let b = fetch(&f.nrm, 1, 0, cb(&f.nrm), &mut at);
                for (off, v) in slots.into_iter().zip(b.chunks_exact(3 * w)) {
                    decode(&mut o[off..off + 3], v);
                }
            }
        }
        for (c, x) in f.col.iter().enumerate() {
            if x.desc != 0 {
                let b = fetch(x, 2 + c as u8, 0, COLOR_BYTES[x.fmt as usize & 7], &mut at);
                let off = LOC_OFFSETS[2 + c] as usize;
                o[off..off + 4].copy_from_slice(&color(&b, x.fmt));
            }
        }
        for (t, x) in f.tex.iter().enumerate() {
            if x.desc != 0 {
                let b = fetch(x, 4 + t as u8, 0, cb(x), &mut at);
                let w = COMP_BYTES[x.fmt as usize & 7];
                let off = LOC_OFFSETS[4 + t] as usize;
                for k in 0..x.comps as usize {
                    o[off + k] = comp(&b[k * w..], x.fmt, x.scale);
                }
            }
        }
    }
}

/// The vertex order that draws `prim` from `count` vertices as a list
/// (triangle, line or point), and that list's topology. Quads split as
/// (0 1 2) (0 2 3); strips alternate winding so every triangle keeps the
/// first one's; fans share vertex 0.
pub fn expand(prim: Primitive, count: usize) -> (Topology, Vec<u32>) {
    let n = count as u32;
    match prim {
        Primitive::Quads => (
            Topology::Triangles,
            (0..n / 4)
                .flat_map(|q| [0, 1, 2, 0, 2, 3].map(|k| 4 * q + k))
                .chain((n % 4 == 3).then(|| n - 3..n).into_iter().flatten())
                .collect(),
        ),
        Primitive::Triangles => (Topology::Triangles, (0..n / 3 * 3).collect()),
        Primitive::TriangleStrip => (
            Topology::Triangles,
            (2..n)
                .flat_map(|i| {
                    if i % 2 == 0 {
                        [i - 2, i - 1, i]
                    } else {
                        [i - 1, i - 2, i]
                    }
                })
                .collect(),
        ),
        Primitive::TriangleFan => (
            Topology::Triangles,
            (2..n).flat_map(|i| [0, i - 1, i]).collect(),
        ),
        Primitive::Lines => (Topology::Lines, (0..n / 2 * 2).collect()),
        Primitive::LineStrip => (Topology::Lines, (1..n).flat_map(|i| [i - 1, i]).collect()),
        Primitive::Points => (Topology::Points, (0..n).collect()),
    }
}

/// `verts` (whole vertices of [`RAW_FLOATS`] floats) in the order
/// `order` gives.
pub fn gather(verts: &[f32], order: &[u32]) -> Vec<f32> {
    let mut out = Vec::with_capacity(order.len() * RAW_FLOATS);
    for &i in order {
        let s = i as usize * RAW_FLOATS;
        out.extend_from_slice(&verts[s..s + RAW_FLOATS]);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cp_with(regs: &[(u8, u32)]) -> [u32; 256] {
        let mut cp = [0; 256];
        for &(r, v) in regs {
            cp[r as usize] = v;
        }
        cp
    }

    #[test]
    fn missing_normals_reuse_the_last_raw_vector_across_draws() {
        let mut latch = [0.0; 3];
        let mut verts = [0.0; 2 * RAW_FLOATS];
        verts[3] = 1.0;
        verts[RAW_FLOATS + 4] = -0.5;
        latch_normal(1 << 11, &mut verts, &mut latch);
        latch_normal(2 << 11, &mut [], &mut latch);
        verts.fill(0.0);
        latch_normal(0, &mut verts, &mut latch);
        for row in verts.as_chunks::<RAW_FLOATS>().0 {
            assert_eq!(row[3..6], [0.0, -0.5, 0.0]);
        }
    }

    #[test]
    fn loader_reuses_layout_not_array_bytes_or_absent_attributes() {
        let mut loader = Loader::default();
        let mut cp = cp_with(&[(CP_VCD_LO, 2 << 9), (CP_ARRAY_STRIDE, 2)]);
        let mut ram = [2, 3, 4, 5, 6];
        let first = loader.unpack(&cp, 0, 2, &[0, 1], &ram);
        assert_eq!(&first[..2], &[2., 3.]);
        let ptr = first.as_ptr();
        ram[0] = 7;
        let next = loader.unpack(&cp, 0, 1, &[0], &ram);
        assert_eq!(next.as_ptr(), ptr);
        assert_eq!(&next[..2], &[7., 3.]);
        cp[CP_ARRAY_BASE as usize] = 0x8000_0002;
        assert_eq!(&loader.unpack(&cp, 0, 1, &[1], &ram)[..2], &[6., 0.]);
        assert_eq!(loader.builds, 1);
        cp[CP_VAT_A as usize] = 1;
        assert_eq!(&loader.unpack(&cp, 0, 1, &[0], &ram)[..3], &[4., 5., 6.]);
        cp[CP_VCD_LO as usize] = 1 << 9;
        assert_eq!(
            &loader.unpack(&cp, 0, 1, &[9, 8, 7], &ram)[..3],
            &[9., 8., 7.]
        );
        cp[CP_VCD_LO as usize] = 0;
        assert_eq!(loader.unpack(&cp, 0, 1, &[], &ram), &[0.; RAW_FLOATS]);
        assert_eq!(loader.builds, 4);
    }

    #[test]
    fn lesson8s_f32_vertex_unpacks_to_its_locations() {
        // Position xyz, normal, texture 0 st, all direct f32.
        let cp = cp_with(&[
            (CP_VCD_LO, 1 << 9 | 1 << 11),
            (CP_VCD_HI, 1),
            (CP_VAT_A, 1 | 4 << 1 | 4 << 10 | 1 << 21 | 4 << 22),
        ]);
        let vals = [-1.0f32, 1.0, 1.0, -1.0, 1.0, 1.0, 1.0, 0.0];
        let data: Vec<u8> = vals.iter().flat_map(|v| v.to_be_bytes()).collect();
        assert_eq!(Format::of(&cp, 0).size(), 32);
        let out = unpack(&cp, 0, 1, &data, &mut |_, n| vec![0; n]);
        assert_eq!(&out[0..6], &vals[0..6]);
        assert_eq!(&out[14..16], &vals[6..8], "texcoord 0 at float 14");
        assert_eq!(&out[6..14], &[0.0; 8], "absent colours are zero");
    }

    #[test]
    fn fixed_point_formats_take_their_fractions() {
        // Position s16 xy with 8 fraction bits; texture 0 u8 s, 7 bits;
        // normal s8 (scale 1/64).
        let cp = cp_with(&[
            (CP_VCD_LO, 1 << 9 | 1 << 11),
            (CP_VCD_HI, 1),
            (CP_VAT_A, 3 << 1 | 8 << 4 | 1 << 10 | 7 << 25),
        ]);
        let mut data = Vec::new();
        data.extend((-384i16).to_be_bytes());
        data.extend(128i16.to_be_bytes());
        data.extend([64u8, 0xC0, 32]);
        data.push(64);
        let f = Format::of(&cp, 0);
        assert_eq!(f.size(), 4 + 3 + 1);
        let out = unpack(&cp, 0, 1, &data, &mut |_, n| vec![0; n]);
        assert_eq!(&out[0..3], &[-1.5, 0.5, 0.0], "z is 0 for xy positions");
        assert_eq!(&out[3..6], &[1.0, -1.0, 0.5]);
        assert_eq!(&out[14..16], &[0.5, 0.0], "s only: t is zero");
    }

    #[test]
    fn colours_unpack_in_every_format() {
        assert_eq!(color(&[0xF8, 0x1F], 0), [1.0, 0.0, 1.0, 1.0]);
        assert_eq!(color(&[255, 0, 51], 1), [1.0, 0.0, 0.2, 1.0]);
        assert_eq!(color(&[0xF0, 0x0F], 3), [1.0, 0.0, 0.0, 1.0]);
        // RGBA6666: r 63, g 0, b 63, a 0.
        assert_eq!(color(&[0xFC, 0x0F, 0xC0], 4), [1.0, 0.0, 1.0, 0.0]);
        assert_eq!(color(&[0, 255, 0, 255], 5), [0.0, 1.0, 0.0, 1.0]);
        // Mid values widen by bit repetition, to whole 8-bit values:
        // RGB565 r 5 -> 41, g 10 -> 40, b 17 -> 140; RGBA6666 r 10 -> 40,
        // g 33 -> 134 (33 / 63 would give 133.57).
        let k = |v: [f32; 4]| v.map(|x| x / 255.0);
        assert_eq!(color(&[0x29, 0x51], 0), k([41.0, 40.0, 140.0, 255.0]));
        let v: u32 = 10 << 18 | 33 << 12;
        let b = [(v >> 16) as u8, (v >> 8) as u8, v as u8];
        assert_eq!(color(&b, 4), k([40.0, 134.0, 0.0, 0.0]));
    }

    #[test]
    fn indexed_attributes_read_their_arrays() {
        // Matrix index, position 16-bit index (f32 xyz), colour 0 8-bit
        // index (RGBA8888).
        let cp = cp_with(&[
            (CP_VCD_LO, 1 | 3 << 9 | 2 << 13),
            (CP_VAT_A, 1 | 4 << 1 | 5 << 14),
            (CP_ARRAY_BASE, 0x100),
            (CP_ARRAY_STRIDE, 12),
            (CP_ARRAY_BASE + 2, 0x200),
            (CP_ARRAY_STRIDE + 2, 4),
        ]);
        let mut ram = vec![0u8; 0x300];
        for (k, v) in [3.0f32, 4.0, 5.0].iter().enumerate() {
            let at = 0x100 + 12 * 2 + 4 * k;
            ram[at..at + 4].copy_from_slice(&v.to_be_bytes());
        }
        ram[0x200 + 4..0x200 + 8].copy_from_slice(&[255, 0, 0, 255]);
        let data = [6u8, 0, 2, 1];
        assert_eq!(Format::of(&cp, 0).size(), 4);
        let out = unpack(&cp, 0, 1, &data, &mut |a, n| {
            ram[a as usize..a as usize + n].to_vec()
        });
        assert_eq!(&out[0..3], &[3.0, 4.0, 5.0]);
        assert_eq!(&out[6..10], &[1.0, 0.0, 0.0, 1.0]);
        assert_eq!(out[30], 6.0, "the matrix index at float 30");
    }

    #[test]
    fn the_format_size_matches_the_decoder() {
        let cp = cp_with(&[
            (CP_VCD_LO, 1 | 0x1FE | 3 << 9 | 1 << 11 | 1 << 13 | 2 << 15),
            (CP_VCD_HI, 0xFFFF),
            (CP_VAT_A, 1 | 3 << 1 | 1 << 9 | 3 << 10 | 2 << 14 | 1 << 21),
            (CP_VAT_B, 0x0804_0201),
            (CP_VAT_C, 0x0123_4567),
        ]);
        let mut d = crate::Decoder::default();
        let mut s = Vec::new();
        for (r, v) in
            [CP_VCD_LO, CP_VCD_HI, CP_VAT_A, CP_VAT_B, CP_VAT_C].map(|r| (r, cp[r as usize]))
        {
            s.push(0x08);
            s.push(r);
            s.extend(v.to_be_bytes());
        }
        d.decode(&s).expect("decodes");
        assert_eq!(Format::of(&cp, 0).size(), d.vertex_size(0));
    }

    #[test]
    fn quads_strips_and_fans_become_triangle_lists() {
        assert_eq!(
            expand(Primitive::Quads, 8),
            (
                Topology::Triangles,
                vec![0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7]
            )
        );
        assert_eq!(
            expand(Primitive::TriangleStrip, 5).1,
            vec![0, 1, 2, 2, 1, 3, 2, 3, 4]
        );
        assert_eq!(
            expand(Primitive::TriangleFan, 5).1,
            vec![0, 1, 2, 0, 2, 3, 0, 3, 4]
        );
        assert_eq!(
            expand(Primitive::LineStrip, 3),
            (Topology::Lines, vec![0, 1, 1, 2])
        );
        assert_eq!(expand(Primitive::Points, 2), (Topology::Points, vec![0, 1]));
        assert_eq!(
            expand(Primitive::Triangles, 7).1.len(),
            6,
            "a partial triangle is dropped"
        );
        let v: Vec<f32> = (0..2 * RAW_FLOATS).map(|x| x as f32).collect();
        let g = gather(&v, &[1, 0]);
        assert_eq!((g[0], g[RAW_FLOATS]), (RAW_FLOATS as f32, 0.0));
    }
}
