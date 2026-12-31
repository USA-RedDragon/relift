//! Typed PIX1 restrictions on top of the ordinary image form and host pin.

use super::{DOMAIN, Tx, op, reject};
use crate::lower::tx::fast_sample;

fn require(t: &mut Tx, fault: u32, word: u32, mask: u32, expected: u32) {
    let value = t.opk(op::BITWISE_AND, word, mask);
    let bad = t.testk(op::I_NOT_EQUAL, value, expected);
    reject(t, fault, bad, DOMAIN);
}

fn layers(t: &mut Tx, slices: u32) -> (u32, u32) {
    let first = t.opk(op::SHIFT_RIGHT_LOGICAL, slices, 16);
    let last = t.opk(op::BITWISE_AND, slices, 8191);
    let end = t.opk(op::I_ADD, last, 1);
    (first, end)
}

fn cube(t: &mut Tx, fault: u32, words: [u32; 12], first: u32, end: u32) {
    require(t, fault, words[0], 15, 0);
    for boundary in [first, end] {
        let rem = t.opk(op::U_MOD, boundary, 6);
        let partial = t.nz(rem);
        reject(t, fault, partial, DOMAIN);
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
    reject(t, fault, bad, DOMAIN);
}

/// Validate the relative face code before views::cube removes the holes.
/// Bound the conversion itself even on a faulted, non-finite invocation.
pub(super) fn face(t: &mut Tx, fault: u32, bits: u32, slices: u32) {
    let bounded = t.testk(op::U_LESS_THAN, bits, 16384.0f32.to_bits());
    let zero = t.cu(0);
    let safe = t.sel(bounded, bits, zero);
    let coord = t.f(safe);
    let code = t.un(op::CONVERT_F_TO_U, coord);
    let float = t.m.t_f32();
    let exact = t.m.emit(op::CONVERT_U_TO_F, float, &[code]);
    let exact = t.u(exact);
    let invalid = t.test(op::I_NOT_EQUAL, exact, bits);
    let face = t.opk(op::BITWISE_AND, code, 7);
    let hole = t.testk(op::U_GREATER_THAN, face, 5);
    let index = t.opk(op::SHIFT_RIGHT_LOGICAL, code, 3);
    let (first, end) = layers(t, slices);
    let count = t.op(op::I_SUB, end, first);
    let groups = t.opk(op::U_DIV, count, 6);
    let inside = t.test(op::U_LESS_THAN, index, groups);
    let outside = t.not_b(inside);
    let bad = t.or_b(invalid, hole);
    let bad = t.or_b(bad, outside);
    reject(t, fault, bad, DOMAIN);
}

pub(super) fn domain(t: &mut Tx, fault: u32, words: [u32; 12], fetch: bool, dim: u32) {
    let format = if dim == 257 { 22 } else { 56 };
    let (height_mask, layout, reserved) = match dim {
        257 => (0xf000_3000, 0x9000_0804, u32::MAX),
        1 => (0xf000_3000, 0x9000_0fac, u32::MAX),
        5 => (0xf000_3000, 0xd000_0fac, 0xe000_e000),
        0 => (0xffff_f000, 0x8000_0fac, u32::MAX),
        2 => (0xf000_3000, 0xa000_0fac, 0xffff_e000),
        3 => (0xf000_3000, 0xb050_0fac, 0xe000_e000),
        _ => unreachable!(),
    };
    for (index, mask, expected) in [
        (1, 0x3fff_ff00, format << 20),
        (2, height_mask, 0x8000_0000),
        (3, u32::MAX, layout),
        (4, reserved, 0),
        (5, u32::MAX, 0),
        (6, u32::MAX, 0),
        (7, u32::MAX, 0),
    ] {
        require(t, fault, words[index], mask, expected);
    }
    if matches!(dim, 3 | 5) {
        let (first, end) = layers(t, words[4]);
        let ordered = t.test(op::U_LESS_THAN, first, end);
        let invalid = t.not_b(ordered);
        reject(t, fault, invalid, DOMAIN);
        if dim == 3 {
            cube(t, fault, words, first, end);
        }
    }
    if fetch {
        return;
    }
    let [.., control, lod, filter, border] = words;
    if matches!(dim, 0 | 3) {
        let expected = if dim == 0 { 1 } else { 3 };
        require(t, fault, control, u32::MAX, (expected << 27) | 18);
        for word in [lod, filter, border] {
            require(t, fault, word, u32::MAX, 0);
        }
    } else {
        let control = if dim == 257 {
            t.opk(op::BITWISE_AND, control, !(7 << 12))
        } else {
            control
        };
        let valid = fast_sample::valid(t, [control, lod, filter, border]);
        let invalid = t.not_b(valid);
        let high = t.testk(op::U_GREATER_THAN, lod, (15 * 256) << 12);
        let bad = t.or_b(invalid, high);
        reject(t, fault, bad, DOMAIN);
        if !matches!(dim, 1 | 257) {
            let forbidden = if dim == 2 { 0x03f0_0000 } else { 3 << 24 };
            require(t, fault, filter, forbidden, 0);
        }
    }
}
