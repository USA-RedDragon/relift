//! The immutable table binds an exact S# and T# to a combined 2D sampler.
//! This only checks compatibility. The host must prove the actual bindings.

use super::{Inst, Tx, fast_images, op};
use crate::Isa;

pub(super) fn check(i: &Inst) -> Result<Vec<u32>, &'static str> {
    let [w, z, ..] = i.raw;
    if i.isa != Isa::Ps5 || i.name() != "IMAGE_SAMPLE_LZ" || i.op().opcode != 39 {
        return Err("FAST sample opcode");
    }
    if (w >> 3) & 7 != 1 {
        return Err("FAST sample DIM");
    }
    let mask = (w >> 8) & 15;
    let packed = z >> 31 != 0;
    if mask == 0 || !packed && !matches!(mask, 1 | 2 | 3 | 4 | 7 | 15) {
        return Err("FAST sample DMASK");
    }
    if w & (1 << 12) != 0 {
        return Err("FAST sample UNORM");
    }
    if packed && !mask.count_ones().is_multiple_of(2) {
        return Err("FAST sample D16 partial result word");
    }
    if z & (1 << 30) != 0 {
        return Err("FAST sample A16");
    }
    if w & 6 != 0 && (w & 6 != 2 || !packed && !matches!(mask, 3 | 7)) {
        return Err("FAST sample NSA");
    }
    let image = (z >> 16 & 31) * 4;
    let sampler = (z >> 21 & 31) * 4;
    if image + 8 > 106 || sampler + 4 > 106 {
        return Err("FAST sample descriptor span");
    }
    if image < sampler + 4 && sampler < image + 8 {
        return Err("FAST sample descriptor overlap");
    }
    if (z >> 8 & 255) + fast_images::result_words(i) > 256 {
        return Err("FAST sample destination span");
    }
    fast_images::addresses(i)
}

/// RDNA 2 §8.2.7. Corresponds to draw.c sampled_image's single-level
/// nearest and linear subset. No bias, comparison or border state. LOD
/// zero must survive clamping; equal min/mag and a single view level make
/// mip selection immaterial. Reject reserved fields even in unused words.
pub(super) fn valid(t: &mut Tx, [control, lod, filter, border]: [u32; 4]) -> u32 {
    let mut ok = t.testk(op::I_EQUAL, border, 0);
    for shift in [0, 3, 6] {
        let axis = t.opk(op::SHIFT_RIGHT_LOGICAL, control, shift);
        let mode = t.opk(op::BITWISE_AND, axis, 7);
        let allowed = t.testk(op::U_LESS_THAN, mode, 3);
        ok = t.and_b(ok, allowed);
    }
    let other = t.opk(op::BITWISE_AND, lod, !0xfff000);
    let clean = t.testk(op::I_EQUAL, other, 0);
    ok = t.and_b(ok, clean);
    let mip = t.opk(op::BITWISE_AND, filter, 3 << 26);
    let known = t.testk(op::I_NOT_EQUAL, mip, 3 << 26);
    ok = t.and_b(ok, known);
    let mode = t.opk(op::BITWISE_AND, control, !0x1ff);
    let xy = t.opk(op::BITWISE_AND, filter, !(3 << 26));
    let trunc = t.testk(op::I_EQUAL, mode, 1 << 27);
    let point = t.testk(op::I_EQUAL, xy, 0);
    let nearest = t.and_b(trunc, point);
    let plain = t.testk(op::I_EQUAL, mode, 0);
    let linear = t.testk(op::I_EQUAL, xy, 5 << 20);
    let linear_z = t.testk(op::I_EQUAL, xy, 0x0250_0000);
    let either = t.or_b(linear, linear_z);
    let bilinear = t.and_b(plain, either);
    let supported = t.or_b(nearest, bilinear);
    t.and_b(ok, supported)
}
