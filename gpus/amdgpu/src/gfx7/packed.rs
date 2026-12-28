//! Sea Islands chapter 12, packed and subword operations. GFX7 VOP3a
//! output scaling precedes clamping; only the unsigned-byte conversions
//! here produce floating-point results in the long form.
use super::{Module, op};

fn extract(m: &mut Module, x: u32, offset: u32, width: u32, signed: bool) -> u32 {
    let u = m.t_u32();
    let start = m.c_u32(offset);
    let bits = m.c_u32(width);
    m.emit(
        if signed {
            op::BIT_FIELD_S_EXTRACT
        } else {
            op::BIT_FIELD_U_EXTRACT
        },
        u,
        &[x, start, bits],
    )
}

pub(super) fn convert(m: &mut Module, code: u32, a: u32, scale: u32, clamp: bool) -> u32 {
    let u = m.t_u32();
    let f = m.t_f32();
    let (value, operation, factor) = if code == 0x18e {
        (extract(m, a, 0, 4, true), op::CONVERT_S_TO_F, 0.0625f32)
    } else {
        (
            extract(m, a, (code - 0x191) * 8, 8, false),
            op::CONVERT_U_TO_F,
            [1., 2., 4., 0.5][scale as usize],
        )
    };
    let base = m.emit(operation, f, &[value]);
    let k = m.c_f32(factor.to_bits());
    let mut result = m.emit(op::F_MUL, f, &[base, k]);
    if clamp {
        let flag = m.t_bool();
        let one = m.c_f32(1f32.to_bits());
        let above = m.emit(op::F_ORD_GREATER_THAN, flag, &[result, one]);
        result = m.select(f, above, one, result);
    }
    m.bitcast(u, result)
}

fn half(m: &mut Module, x: u32, signed: bool) -> u32 {
    let u = m.t_u32();
    let flag = m.t_bool();
    let high = m.c_u32(if signed { 32767 } else { 65535 });
    let above = m.emit(
        if signed {
            op::S_GREATER_THAN
        } else {
            op::U_GREATER_THAN
        },
        flag,
        &[x, high],
    );
    let mut v = m.select(u, above, high, x);
    if signed {
        let low = m.c_u32((-32768i32) as u32);
        let below = m.emit(op::S_LESS_THAN, flag, &[v, low]);
        v = m.select(u, below, low, v);
    }
    extract(m, v, 0, 16, false)
}

pub(super) fn binary(m: &mut Module, code: u32, a: u32, b: u32) -> u32 {
    let u = m.t_u32();
    if matches!(code, 0x130 | 0x131) {
        let [lo, hi] = [a, b].map(|x| half(m, x, code == 0x131));
        let shift = m.c_u32(16);
        let high = m.emit(op::SHIFT_LEFT_LOGICAL, u, &[hi, shift]);
        return m.emit(op::BITWISE_OR, u, &[lo, high]);
    }
    let signed = matches!(code, 0x10a | 0x16c);
    let ty = if signed { m.t_i32() } else { u };
    let pair = m.t_struct_cached(&[ty, ty]);
    let inputs = [a, b].map(|x| {
        let v = if code < 0x110 {
            extract(m, x, 0, 24, signed)
        } else {
            x
        };
        if signed { m.bitcast(ty, v) } else { v }
    });
    let product = m.emit(
        if signed {
            op::S_MUL_EXTENDED
        } else {
            op::U_MUL_EXTENDED
        },
        pair,
        &inputs,
    );
    let high = m.emit(op::COMPOSITE_EXTRACT, ty, &[product, 1]);
    if signed { m.bitcast(u, high) } else { high }
}

fn pixels(m: &mut Module, code: u32, a: u32, b: u32, c: u32) -> u32 {
    let u = m.t_u32();
    let flag = m.t_bool();
    let one = m.c_u32(1);
    let width = match code {
        0x15c => 16,
        0x15d => 32,
        _ => 8,
    };
    let mut sum = m.c_u32(0);
    for i in 0..32 / width {
        let offset = i * width;
        let [x, y] = [a, b].map(|v| extract(m, v, offset, width, false));
        let term = if code == 0x14d {
            let round = extract(m, c, offset, 1, false);
            let total = m.emit(op::I_ADD, u, &[x, y]);
            let plus = m.emit(op::I_ADD, u, &[total, round]);
            let avg = m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[plus, one]);
            let pos = m.c_u32(offset);
            m.emit(op::SHIFT_LEFT_LOGICAL, u, &[avg, pos])
        } else {
            let ge = m.emit(op::U_GREATER_THAN, flag, &[x, y]);
            let xy = m.emit(op::I_SUB, u, &[x, y]);
            let yx = m.emit(op::I_SUB, u, &[y, x]);
            m.select(u, ge, xy, yx)
        };
        sum = m.emit(op::I_ADD, u, &[sum, term]);
    }
    if code == 0x14d {
        return sum;
    }
    if code == 0x15b {
        let n = m.c_u32(16);
        sum = m.emit(op::SHIFT_LEFT_LOGICAL, u, &[sum, n]);
    }
    m.emit(op::I_ADD, u, &[c, sum])
}

pub(super) fn three(m: &mut Module, code: u32, a: u32, b: u32, c: u32) -> u32 {
    let u = m.t_u32();
    let flag = m.t_bool();
    match code {
        0x142 | 0x143 => {
            let xy = [a, b].map(|x| extract(m, x, 0, 24, code == 0x142));
            let product = m.emit(op::I_MUL, u, &xy);
            m.emit(op::I_ADD, u, &[product, c])
        }
        0x148 | 0x149 => {
            let offset = extract(m, b, 0, 5, false);
            let width = extract(m, c, 0, 5, false);
            let limit = m.c_u32(32);
            let available = m.emit(op::I_SUB, u, &[limit, offset]);
            let short = m.emit(op::U_LESS_THAN, flag, &[width, available]);
            let count = m.select(u, short, width, available);
            m.emit(
                if code == 0x149 {
                    op::BIT_FIELD_S_EXTRACT
                } else {
                    op::BIT_FIELD_U_EXTRACT
                },
                u,
                &[a, offset, count],
            )
        }
        0x14a => {
            let yes = m.emit(op::BITWISE_AND, u, &[a, b]);
            let inverse = m.emit(op::NOT, u, &[a]);
            let no = m.emit(op::BITWISE_AND, u, &[inverse, c]);
            m.emit(op::BITWISE_OR, u, &[yes, no])
        }
        0x14e => {
            let n = extract(m, c, 0, 5, false);
            super::sop2::shift(m, 33, [b, a], n)[0]
        }
        _ => pixels(m, code, a, b, c),
    }
}
