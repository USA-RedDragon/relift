//! Single-level explicit views. The host must also match the actual backing.

use super::{FAULT, Tx, Wave, op};
use crate::lower::tx::fast_sample;

fn require(t: &mut Tx, wave: Wave, word: u32, mask: u32, expected: u32) {
    let value = t.opk(op::BITWISE_AND, word, mask);
    let bad = t.testk(op::I_NOT_EQUAL, value, expected);
    wave.fail(t, bad, FAULT);
}

fn layers(t: &mut Tx, slices: u32) -> (u32, u32) {
    let first = t.opk(op::SHIFT_RIGHT_LOGICAL, slices, 16);
    let last = t.opk(op::BITWISE_AND, slices, 8191);
    let end = t.opk(op::I_ADD, last, 1);
    (first, end)
}

fn cube(t: &mut Tx, wave: Wave, words: [u32; 12], first: u32, end: u32) {
    require(t, wave, words[0], 15, 0);
    for boundary in [first, end] {
        let rem = t.opk(op::U_MOD, boundary, 6);
        let partial = t.nz(rem);
        wave.fail(t, partial, FAULT);
    }
    let low = t.opk(op::SHIFT_RIGHT_LOGICAL, words[1], 30);
    let high = t.opk(op::SHIFT_LEFT_LOGICAL, words[2], 2);
    let high = t.opk(op::BITWISE_AND, high, 0x3ffc);
    let x = t.op(op::BITWISE_OR, high, low);
    let y = t.opk(op::SHIFT_RIGHT_LOGICAL, words[2], 14);
    let y = t.opk(op::BITWISE_AND, y, 16383);
    let unequal = t.test(op::I_NOT_EQUAL, x, y);
    let width = t.opk(op::I_ADD, x, 1);
    let extra = t.op(op::BITWISE_AND, x, width);
    let irregular = t.nz(extra);
    let bad = t.or_b(unequal, irregular);
    wave.fail(t, bad, FAULT);
}

/// Require exact relative layers, or face codes before views::cube removes holes.
/// Bound the conversion itself even on a faulted, non-finite invocation.
pub(super) fn layer(t: &mut Tx, wave: Wave, bits: u32, slices: u32, cube: bool) {
    let bounded = t.testk(op::U_LESS_THAN, bits, 16384.0f32.to_bits());
    let zero = t.cu(0);
    let safe = t.sel(bounded, bits, zero);
    let coord = t.f(safe);
    let code = t.un(op::CONVERT_F_TO_U, coord);
    let float = t.m.t_f32();
    let exact = t.m.emit(op::CONVERT_U_TO_F, float, &[code]);
    let exact = t.u(exact);
    let invalid = t.test(op::I_NOT_EQUAL, exact, bits);
    let (first, end) = layers(t, slices);
    let count = t.op(op::I_SUB, end, first);
    if !cube {
        let outside = t.test(op::U_GREATER_THAN_EQUAL, code, count);
        let bad = t.or_b(invalid, outside);
        wave.fail(t, bad, FAULT);
        return;
    }
    let face = t.opk(op::BITWISE_AND, code, 7);
    let hole = t.testk(op::U_GREATER_THAN, face, 5);
    let index = t.opk(op::SHIFT_RIGHT_LOGICAL, code, 3);
    let groups = t.opk(op::U_DIV, count, 6);
    let inside = t.test(op::U_LESS_THAN, index, groups);
    let outside = t.not_b(inside);
    let bad = t.or_b(invalid, hole);
    let bad = t.or_b(bad, outside);
    wave.fail(t, bad, FAULT);
}

pub(super) fn domain(t: &mut Tx, wave: Wave, words: [u32; 12], fetch: bool, dim: u32) {
    let layout = ((8 + dim) << 28) | 0xfac | if dim == 3 { 5 << 20 } else { 0 };
    let reserved = match dim {
        0 | 1 => u32::MAX,
        2 => 0xffff_e000,
        _ => 0xe000_e000,
    };
    let height_mask = if dim == 0 { 0xffff_f000 } else { 0xf000_3000 };
    for (index, mask, expected) in [
        (1, 0x3fff_ff00, 56 << 20),
        (2, height_mask, 0x8000_0000),
        (3, u32::MAX, layout),
        (4, reserved, 0),
        (5, u32::MAX, 0),
        (6, u32::MAX, 0),
        (7, u32::MAX, 0),
    ] {
        require(t, wave, words[index], mask, expected);
    }
    if matches!(dim, 3 | 5) {
        let (first, end) = layers(t, words[4]);
        let ordered = t.test(op::U_LESS_THAN, first, end);
        let invalid = t.not_b(ordered);
        wave.fail(t, invalid, FAULT);
        if dim == 3 {
            cube(t, wave, words, first, end);
        }
    }
    if fetch {
        return;
    }
    let [.., control, lod, filter, border] = words;
    if matches!(dim, 0 | 3) {
        let expected = if dim == 0 { 1 } else { 3 };
        require(t, wave, control, u32::MAX, (expected << 27) | 18);
        for word in [lod, filter, border] {
            require(t, wave, word, u32::MAX, 0);
        }
    } else {
        let valid = fast_sample::valid(t, [control, lod, filter, border]);
        let invalid = t.not_b(valid);
        let high = t.testk(op::U_GREATER_THAN, lod, (15 * 256) << 12);
        let bad = t.or_b(invalid, high);
        wave.fail(t, bad, FAULT);
        if dim != 1 {
            let forbidden = if dim == 2 { 0x03f0_0000 } else { 3 << 24 };
            require(t, wave, filter, forbidden, 0);
        }
    }
}
