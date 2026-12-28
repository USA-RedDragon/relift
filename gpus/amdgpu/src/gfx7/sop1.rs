//! Sea Islands §§5, 6 and 13. Scalar pairs stay in low/high order;
//! only the search and reversal operations exchange their halves.
//! Table 13-3: QUADMASK_B64 zeros the high 48 bits of a pair.
use relift_gpu_nv::spirv::{Module, op};

fn quads(m: &mut Module, a: u32, expand: bool) -> u32 {
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let mut result = zero;
    for i in 0..8 {
        let mask = m.c_u32(15 << (4 * i));
        let bits = m.emit(op::BITWISE_AND, u, &[a, mask]);
        let set = m.emit(op::I_NOT_EQUAL, flag, &[bits, zero]);
        let full = if expand { mask } else { m.c_u32(1 << i) };
        let value = m.select(u, set, full, zero);
        result = m.emit(op::BITWISE_OR, u, &[result, value]);
    }
    result
}

pub(super) fn search(m: &mut Module, code: u8, mut pair: [u32; 2], wide: bool) -> u32 {
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let one = m.c_u32(1);
    let none = m.c_u32(u32::MAX);
    let invert = if code >= 23 {
        let shift = m.c_u32(31);
        m.emit(
            op::SHIFT_RIGHT_ARITHMETIC,
            u,
            &[pair[usize::from(wide)], shift],
        )
    } else if code <= 18 {
        none
    } else {
        zero
    };
    for part in &mut pair[..=usize::from(wide)] {
        *part = m.emit(op::BITWISE_XOR, u, &[*part, invert]);
        if code >= 21 {
            *part = m.emit(op::BIT_REVERSE, u, &[*part]);
        }
    }
    if wide && code >= 21 {
        pair.swap(0, 1);
    }
    let mut found = none;
    for i in (0..=usize::from(wide)).rev() {
        let value = pair[i];
        let neg = m.emit(op::I_SUB, u, &[zero, value]);
        let bit = m.emit(op::BITWISE_AND, u, &[neg, value]);
        let before = m.emit(op::I_SUB, u, &[bit, one]);
        let mut count = m.emit(op::BIT_COUNT, u, &[before]);
        if i == 1 {
            let base = m.c_u32(32);
            count = m.emit(op::I_ADD, u, &[base, count]);
        }
        let set = m.emit(op::I_NOT_EQUAL, flag, &[value, zero]);
        found = m.select(u, set, count, found);
    }
    found
}

pub(super) fn operand(
    m: &mut Module,
    s: &[u32; 104],
    src: u8,
    literal: Option<u32>,
    scc: Option<u32>,
    pair: bool,
    signed: bool,
) -> Result<[u32; 2], String> {
    let u = m.t_u32();
    let zero = m.c_u32(0);
    let one = m.c_u32(1);
    let mut a = match src {
        253 => m.select(u, scc.ok_or("gfx7: undefined SCC")?, one, zero),
        255 => m.c_u32(literal.ok_or("gfx7: missing scalar literal")?),
        _ => super::source(m, &[0; 256], s, src.into())?,
    };
    let b = if pair {
        match src {
            0..=103 if src.is_multiple_of(2) => super::source(m, &[0; 256], s, u32::from(src) + 1)?,
            0..=103 => return Err("gfx7: odd scalar pair source".into()),
            193..=208 => m.c_u32(u32::MAX),
            240..=247 => {
                a = zero;
                m.c_u32(
                    [0.5f64, -0.5, 1., -1., 2., -2., 4., -4.][usize::from(src - 240)]
                        .to_bits()
                        .wrapping_shr(32) as u32,
                )
            }
            255 if signed => m.c_u32((literal.unwrap() as i32 >> 31) as u32),
            _ => zero,
        }
    } else {
        zero
    };
    Ok([a, b])
}

pub(super) fn emit(
    m: &mut Module,
    word: u32,
    s: &mut [u32; 104],
    literal: Option<u32>,
    scc: &mut Option<u32>,
) -> Result<(), String> {
    let code = (word >> 8) as u8;
    let src = word as u8;
    let dst = ((word >> 16) & 127) as usize;
    let pair = code <= 24 && code.is_multiple_of(2) || code == 45;
    let wide = matches!(code, 4 | 6 | 8 | 10 | 12 | 28 | 30 | 45);
    if wide && !dst.is_multiple_of(2) {
        return Err("gfx7: odd scalar pair destination".into());
    }
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let one = m.c_u32(1);
    let [a, b] = operand(m, s, src, literal, *scc, pair, code == 24)?;
    let mut result = [a, b];
    if matches!(code, 17..=24) {
        result[0] = search(m, code, result, pair);
    } else {
        for i in 0..=usize::from(wide) {
            let old = s[dst + i];
            if old == 0 && matches!(code, 5 | 6 | 27..=30) {
                return Err("gfx7: undefined scalar destination".into());
            }
            let x = result[i];
            result[i] = match code {
                3 | 4 => x,
                5 | 6 => m.select(u, scc.ok_or("gfx7: undefined SCC")?, x, old),
                7 | 8 => m.emit(op::NOT, u, &[x]),
                9 | 10 => quads(m, x, true),
                11 | 12 => m.emit(op::BIT_REVERSE, u, &[if wide { [b, a][i] } else { a }]),
                13..=16 => {
                    let lo = m.emit(op::BIT_COUNT, u, &[a]);
                    let hi = m.emit(op::BIT_COUNT, u, &[b]);
                    let sum = m.emit(op::I_ADD, u, &[lo, hi]);
                    if code < 15 {
                        let width = m.c_u32(if pair { 64 } else { 32 });
                        m.emit(op::I_SUB, u, &[width, sum])
                    } else {
                        sum
                    }
                }
                25 | 26 => {
                    let width = m.c_u32(if code == 25 { 8 } else { 16 });
                    m.emit(op::BIT_FIELD_S_EXTRACT, u, &[a, zero, width])
                }
                27..=30 => {
                    let mask = m.c_u32(31);
                    let index = m.emit(op::BITWISE_AND, u, &[a, mask]);
                    let bit = m.emit(op::SHIFT_LEFT_LOGICAL, u, &[one, index]);
                    let changed = if code <= 28 {
                        let keep = m.emit(op::NOT, u, &[bit]);
                        m.emit(op::BITWISE_AND, u, &[old, keep])
                    } else {
                        m.emit(op::BITWISE_OR, u, &[old, bit])
                    };
                    if wide {
                        let high = m.c_u32(32);
                        let part = m.emit(op::BITWISE_AND, u, &[a, high]);
                        let select =
                            m.emit(op::I_EQUAL, flag, &[part, if i == 0 { zero } else { high }]);
                        m.select(u, select, changed, old)
                    } else {
                        changed
                    }
                }
                52 => super::sop2::emit(m, 44, a, zero, scc)?,
                45 if i == 1 => zero,
                44 | 45 => {
                    let lo = quads(m, a, false);
                    let hi = quads(m, b, false);
                    let shift = m.c_u32(8);
                    let high = m.emit(op::SHIFT_LEFT_LOGICAL, u, &[hi, shift]);
                    m.emit(op::BITWISE_OR, u, &[lo, high])
                }
                _ => unreachable!(),
            };
        }
    }
    if matches!(code,7..=10|13..=16|44|45) {
        let bits = if wide {
            m.emit(op::BITWISE_OR, u, &result)
        } else {
            result[0]
        };
        *scc = Some(m.emit(op::I_NOT_EQUAL, flag, &[bits, zero]));
    }
    s[dst] = result[0];
    if wide {
        s[dst + 1] = result[1];
    }
    Ok(())
}
