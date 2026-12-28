//! Sea Islands 1.3 chapters 6 and 13: integer VOP2 and VOP3a.

use super::{Module, op};

fn ordered(m: &mut Module, a: u32, b: u32, signed: bool, maximum: bool) -> u32 {
    let boolean = m.t_bool();
    let uint = m.t_u32();
    let cmp = if signed {
        op::S_LESS_THAN
    } else {
        op::U_LESS_THAN
    };
    let less = m.emit(cmp, boolean, &[a, b]);
    if maximum {
        m.select(uint, less, b, a)
    } else {
        m.select(uint, less, a, b)
    }
}

pub(super) fn ternary(opcode: u32) -> bool {
    matches!(opcode, 0x142 | 0x143 | 0x148..=0x14a | 0x14d | 0x14e | 0x15a..=0x15d | 0x152 | 0x153 | 0x155 | 0x156 | 0x158 | 0x159)
}

pub(super) fn three(m: &mut Module, opcode: u32, a: u32, b: u32, c: u32) -> u32 {
    if !(0x152..=0x159).contains(&opcode) {
        return super::packed::three(m, opcode, a, b, c);
    }
    let signed = matches!(opcode, 0x152 | 0x155 | 0x158);
    if opcode >= 0x158 {
        let lo = ordered(m, a, b, signed, false);
        let hi = ordered(m, a, b, signed, true);
        let upper = ordered(m, c, hi, signed, false);
        return ordered(m, lo, upper, signed, true);
    }
    let maximum = opcode >= 0x155;
    let first = ordered(m, a, b, signed, maximum);
    ordered(m, first, c, signed, maximum)
}

pub(super) fn binary(m: &mut Module, opcode: u32, a: u32, b: u32) -> Result<u32, String> {
    let u = m.t_u32();
    Ok(match opcode {
        0x10a | 0x10c | 0x130 | 0x131 | 0x16a | 0x16c => super::packed::binary(m, opcode, a, b),
        0x111..=0x114 => ordered(m, a, b, opcode < 0x113, opcode & 1 == 0),
        0x115..=0x11a => {
            let (value, shift) = if opcode & 1 == 0 { (b, a) } else { (a, b) };
            let mask = m.c_u32(31);
            let count = m.emit(op::BITWISE_AND, u, &[shift, mask]);
            let kind = match opcode {
                0x115 | 0x116 => op::SHIFT_RIGHT_LOGICAL,
                0x117 | 0x118 => op::SHIFT_RIGHT_ARITHMETIC,
                _ => op::SHIFT_LEFT_LOGICAL,
            };
            m.emit(kind, u, &[value, count])
        }
        0x11e => {
            let mask = m.c_u32(31);
            let one = m.c_u32(1);
            let width = m.emit(op::BITWISE_AND, u, &[a, mask]);
            let offset = m.emit(op::BITWISE_AND, u, &[b, mask]);
            let end = m.emit(op::SHIFT_LEFT_LOGICAL, u, &[one, width]);
            let bits = m.emit(op::I_SUB, u, &[end, one]);
            m.emit(op::SHIFT_LEFT_LOGICAL, u, &[bits, offset])
        }
        0x122 => {
            let count = m.emit(op::BIT_COUNT, u, &[a]);
            m.emit(op::I_ADD, u, &[count, b])
        }
        0x169 | 0x16b => m.emit(op::I_MUL, u, &[a, b]),
        _ => return Err(format!("gfx7: unsupported vector opcode {opcode:#x}")),
    })
}
