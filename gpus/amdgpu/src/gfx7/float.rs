//! Sea Islands 6.2, 12.1 and 13. The admitted RSRC1 values select
//! flush-input mode and disabled exceptions. ABS precedes NEG.

use super::{Module, op};

fn input(m: &mut Module, bits: u32, abs: bool, neg: bool) -> u32 {
    let u = m.t_u32();
    let boolean = m.t_bool();
    let f = m.t_f32();
    let mask = m.c_u32(0x7fff_ffff);
    let mag = m.emit(op::BITWISE_AND, u, &[bits, mask]);
    let minimum = m.c_u32(0x0080_0000);
    let tiny = m.emit(op::U_LESS_THAN, boolean, &[mag, minimum]);
    let zero = m.c_u32(0);
    let value = m.select(u, tiny, zero, if abs { mag } else { bits });
    let value = m.bitcast(f, value);
    if neg {
        m.emit(op::F_NEGATE, f, &[value])
    } else {
        value
    }
}

pub(crate) fn compare(m: &mut Module, opcode: u32, a: u32, b: u32, abs: u32, neg: u32) -> u32 {
    let boolean = m.t_bool();
    let x = input(m, a, abs & 1 != 0, neg & 1 != 0);
    let y = input(m, b, abs & 2 != 0, neg & 2 != 0);
    let op = match opcode & 15 {
        0 => return m.c_bool(false),
        1 => op::F_ORD_LESS_THAN,
        2 => op::F_ORD_EQUAL,
        3 => op::F_ORD_LESS_THAN_EQUAL,
        4 => op::F_ORD_GREATER_THAN,
        5 => op::F_ORD_NOT_EQUAL,
        6 => op::F_ORD_GREATER_THAN_EQUAL,
        7 | 8 => {
            let left = m.emit(op::F_ORD_EQUAL, boolean, &[x, x]);
            let right = m.emit(op::F_ORD_EQUAL, boolean, &[y, y]);
            let ordered = m.emit(op::LOGICAL_AND, boolean, &[left, right]);
            return if opcode & 15 == 7 {
                ordered
            } else {
                m.emit(op::LOGICAL_NOT, boolean, &[ordered])
            };
        }
        9 => op::F_UNORD_LESS_THAN,
        10 => op::F_UNORD_EQUAL,
        11 => op::F_UNORD_LESS_THAN_EQUAL,
        12 => op::F_UNORD_GREATER_THAN,
        13 => op::F_UNORD_NOT_EQUAL,
        14 => op::F_UNORD_GREATER_THAN_EQUAL,
        _ => return m.c_bool(true),
    };
    m.emit(op, boolean, &[x, y])
}
