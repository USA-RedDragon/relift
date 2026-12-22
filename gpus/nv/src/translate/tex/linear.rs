//! SM86 linear filtering for explicitly specialized, single-level 2D views.
//! Default to ordinary TEX: the numeric kind alone says nothing about the
//! sampler's filter, wrap, or the actual storage precision.
use super::{Ctx, glsl, op};

fn k(c: &mut Ctx, x: f32) -> u32 {
    c.m.c_f32(x.to_bits())
}

fn math(c: &mut Ctx, opcode: u16, x: u32, y: u32) -> u32 {
    let f = c.f32t();
    let r = c.m.emit(opcode, f, &[x, y]);
    c.m.deco(r, 42, &[]);
    r
}

/// Integer coordinates of both taps, and the 8-bit weight of the second.
fn axis(c: &mut Ctx, size: u32, uv: u32, j: u32) -> (u32, u32, u32) {
    let f = c.f32t();
    let i = c.tx_i32();
    let zero = c.m.c_i32(0);
    let one = c.m.c_i32(1);
    let n = c.m.emit(op::COMPOSITE_EXTRACT, i, &[size, j]);
    let end = c.m.emit(op::I_SUB, i, &[n, one]);
    let u = c.m.emit(op::COMPOSITE_EXTRACT, f, &[uv, j]);
    let lo = k(c, 0.0);
    let hi = k(c, 1.0);
    let u = c.ext(f, glsl::N_CLAMP, &[u, lo, hi]);
    let grid = k(c, 2097152.0);
    let q = math(c, op::F_MUL, u, grid);
    let q = c.m.emit(op::CONVERT_F_TO_S, i, &[q]);
    let shift = c.m.c_u32(13);
    let mask = c.m.c_i32(8191);
    let half = c.m.c_i32(4096);
    let high = c.m.emit(op::SHIFT_RIGHT_LOGICAL, i, &[q, shift]);
    let low = c.m.emit(op::BITWISE_AND, i, &[q, mask]);
    let whole = c.m.emit(op::I_MUL, i, &[high, n]);
    let partial = c.m.emit(op::I_MUL, i, &[low, n]);
    let rounded = c.m.emit(op::I_ADD, i, &[partial, half]);
    let extra = c.m.emit(op::SHIFT_RIGHT_LOGICAL, i, &[rounded, shift]);
    let x = c.m.emit(op::I_ADD, i, &[whole, extra]);
    let center = c.m.c_i32(128);
    let x = c.m.emit(op::I_SUB, i, &[x, center]);
    let bits = c.m.c_u32(8);
    let a = c.m.emit(op::SHIFT_RIGHT_ARITHMETIC, i, &[x, bits]);
    let b = c.m.emit(op::I_ADD, i, &[a, one]);
    let a = c.ext(i, glsl::S_CLAMP, &[a, zero, end]);
    let b = c.ext(i, glsl::S_CLAMP, &[b, zero, end]);
    let mask = c.m.c_i32(255);
    let w = c.m.emit(op::BITWISE_AND, i, &[x, mask]);
    (a, b, c.m.emit(op::CONVERT_S_TO_F, f, &[w]))
}

/// Round the magnitude at the half ULP, with ties away from zero. The
/// exponent floor gives a step of 2^-24 throughout the subnormal range.
fn half(c: &mut Ctx, x: u32) -> u32 {
    let f = c.f32t();
    let u = c.u32t();
    let a = c.ext(f, glsl::F_ABS, &[x]);
    let bits = c.as_bits(a);
    let exp = c.tx_opk(op::BITWISE_AND, bits, 0x7f80_0000);
    let min = c.m.c_u32(113 << 23);
    let exp = c.ext(u, glsl::U_MAX, &[exp, min]);
    let step = c.tx_opk(op::I_SUB, exp, 10 << 23);
    let step = c.as_float(step);
    let units = math(c, op::F_DIV, a, step);
    let h = k(c, 0.5);
    let rounded = math(c, op::F_ADD, units, h);
    let rounded = c.ext(f, glsl::FLOOR, &[rounded]);
    let mag = math(c, op::F_MUL, rounded, step);
    let bits = c.as_bits(x);
    let sign = c.tx_opk(op::BITWISE_AND, bits, 0x8000_0000);
    let bits = c.as_bits(mag);
    let signed = c.m.emit(op::BITWISE_OR, u, &[sign, bits]);
    c.as_float(signed)
}

fn filter_half(c: &mut Ctx, taps: [u32; 4], weights: [u32; 4]) -> u32 {
    let f = c.f32t();
    let b = c.boolt();
    let zero = k(c, 0.0);
    // The largest *contributing* corner sets the shared exponent. Discard
    // low significand bits before weighting. With 15 significant bits and
    // weights summing to 256 all products and the sum fit exactly in f32.
    let mut peak = k(c, 2.0_f32.powi(-24));
    for (v, w) in taps.into_iter().zip(weights) {
        let a = c.ext(f, glsl::F_ABS, &[v]);
        let used = c.m.emit(op::F_ORD_LESS_THAN, b, &[zero, w]);
        let a = c.select(f, used, a, zero);
        peak = c.ext(f, glsl::N_MAX, &[peak, a]);
    }
    let bits = c.as_bits(peak);
    let exp = c.tx_opk(op::BITWISE_AND, bits, 0x7f80_0000);
    let grid = c.tx_opk(op::I_SUB, exp, 14 << 23);
    let grid = c.as_float(grid);
    let mut sum = zero;
    for (v, w) in taps.into_iter().zip(weights) {
        let units = math(c, op::F_DIV, v, grid);
        let units = c.ext(f, glsl::TRUNC, &[units]);
        let term = math(c, op::F_MUL, units, w);
        sum = math(c, op::F_ADD, sum, term);
    }
    let inv = k(c, 1.0 / 256.0);
    let scale = math(c, op::F_MUL, grid, inv);
    let value = math(c, op::F_MUL, sum, scale);
    half(c, value)
}

/// Normalize all 16-bit codes with correctly rounded results, even when
/// the driver implements division as a reciprocal multiply. The high part
/// is exact and the low part is less than 1/32767 of the magnitude.
fn normalize(c: &mut Ctx, code: u32, range: f32) -> u32 {
    let inv = k(c, 1.0 / (range + 1.0));
    let high = math(c, op::F_MUL, code, inv);
    let correction = k(c, 1.0 / range);
    let low = math(c, op::F_MUL, high, correction);
    math(c, op::F_ADD, high, low)
}

/// A normalized fetch returns an f32. Recover the original code before
/// filtering; SM86 accumulates signed and unsigned formats differently.
fn filter_norm(c: &mut Ctx, taps: [u32; 4], weights: [u32; 4], range: u32) -> u32 {
    let f = c.f32t();
    let mut sum = k(c, 0.0);
    let scale = k(c, range as f32);
    for (v, w) in taps.into_iter().zip(weights) {
        let raw = math(c, op::F_MUL, v, scale);
        let code = c.ext(f, glsl::ROUND_EVEN, &[raw]);
        let expanded = match range {
            127 => code,
            1023 => {
                // Replicate the high six bits after the ten-bit code.
                let inv = k(c, 1.0 / 16.0);
                let hi = math(c, op::F_MUL, code, inv);
                let hi = c.ext(f, glsl::FLOOR, &[hi]);
                let shift = k(c, 64.0);
                let base = math(c, op::F_MUL, code, shift);
                math(c, op::F_ADD, base, hi)
            }
            3 => {
                let rep = k(c, 21845.0);
                math(c, op::F_MUL, code, rep)
            }
            _ => unreachable!(),
        };
        let product = math(c, op::F_MUL, expanded, w);
        sum = math(c, op::F_ADD, sum, product);
    }
    if range == 127 {
        // SNORM8: expand the weighted sum, not each input. The low
        // correction is an arithmetic shift, including for negatives.
        let inv = k(c, 1.0 / 4096.0);
        let low = math(c, op::F_MUL, sum, inv);
        let low = c.ext(f, glsl::FLOOR, &[low]);
        let shift = k(c, 32.0);
        let low = math(c, op::F_MUL, low, shift);
        let factor = k(c, 258.0);
        let high = math(c, op::F_MUL, sum, factor);
        sum = math(c, op::F_ADD, high, low);
    }
    let half = k(c, 128.0);
    let rounded = math(c, op::F_ADD, sum, half);
    let inv = k(c, 1.0 / 256.0);
    let rounded = math(c, op::F_MUL, rounded, inv);
    let code = c.ext(f, glsl::FLOOR, &[rounded]);
    normalize(c, code, if range == 127 { 32767.0 } else { 65535.0 })
}

pub(super) fn sample(c: &mut Ctx, key: (u32, u32), image: u32, uv: u32, host: u32) -> u32 {
    let next = 0x700 + c.iface.linear_formats.len() as u32;
    let id = *c.iface.linear_formats.entry(key).or_insert(next);
    let fmt = c.m.spec_u32(0, id);
    let b = c.boolt();
    let f = c.f32t();
    let i = c.tx_i32();
    let pair = c.m.t_vec(i, 2);
    let rgba = c.m.t_vec(f, 4);
    let lod = c.m.c_i32(0);
    c.cap(50);
    let size = c.m.emit(op::IMAGE_QUERY_SIZE_LOD, pair, &[image, lod]);
    let (x0, x1, x) = axis(c, size, uv, 0);
    let (y0, y1, y) = axis(c, size, uv, 1);
    let taps = [[x0, y0], [x1, y0], [x0, y1], [x1, y1]].map(|xy| {
        let coord = c.tx_ivec(&xy);
        c.m.emit(op::IMAGE_FETCH, rgba, &[image, coord, 2, lod])
    });
    let full = k(c, 256.0);
    let h = k(c, 0.5);
    let xy = math(c, op::F_MUL, x, y);
    let xy = math(c, op::F_DIV, xy, full);
    let xy = math(c, op::F_ADD, xy, h);
    let d = c.ext(f, glsl::FLOOR, &[xy]);
    let right = math(c, op::F_SUB, x, d);
    let bottom = math(c, op::F_SUB, y, d);
    let top = math(c, op::F_SUB, full, y);
    let a = math(c, op::F_SUB, top, right);
    let weights = [a, right, bottom, d];
    let is_format = |c: &mut Ctx, format| {
        let code = c.m.c_u32(format);
        c.m.spec_op(b, op::I_EQUAL, &[fmt, code])
    };
    let rg = is_format(c, 83);
    let rgba16 = is_format(c, 97);
    let snorm = is_format(c, 38);
    let packed = is_format(c, 64);
    let parts = [0, 1, 2, 3].map(|j| {
        let values = taps.map(|v| c.m.emit(op::COMPOSITE_EXTRACT, f, &[v, j]));
        let half = filter_half(c, values, weights);
        let signed = filter_norm(c, values, weights, 127);
        let unsigned = filter_norm(c, values, weights, if j == 3 { 3 } else { 1023 });
        let norm = c.select(f, snorm, signed, unsigned);
        let normalized = c.m.emit(op::LOGICAL_OR, b, &[snorm, packed]);
        c.select(f, normalized, norm, half)
    });
    let result = c.tx_fvec(&parts);
    let half = c.m.emit(op::LOGICAL_OR, b, &[rg, rgba16]);
    let normalized = c.m.emit(op::LOGICAL_OR, b, &[snorm, packed]);
    let enabled = c.m.emit(op::LOGICAL_OR, b, &[half, normalized]);
    c.select(rgba, enabled, result, host)
}
