//! Sea Islands ISA 1.3, tables 13-4 and 13-5. Keep the 32-bit
//! arithmetic independent of host Int64 support and track SCC in SSA.

use relift_gpu_nv::spirv::{Module, op};

pub(super) fn emit(
    m: &mut Module,
    code: u32,
    a: u32,
    b: u32,
    scc: &mut Option<u32>,
) -> Result<u32, String> {
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let one = m.c_u32(1);
    let value = match code {
        0..=5 => {
            let add = code & 1 == 0;
            let operation = if add { op::I_ADD } else { op::I_SUB };
            let r = m.emit(operation, u, &[a, b]);
            if matches!(code, 2 | 3) {
                let changed = m.emit(op::BITWISE_XOR, u, &[a, r]);
                let other = m.emit(op::BITWISE_XOR, u, &[b, if add { r } else { a }]);
                let overflow = m.emit(op::BITWISE_AND, u, &[changed, other]);
                *scc = Some(m.emit(op::S_LESS_THAN, flag, &[overflow, zero]));
                return Ok(r);
            }
            let carry = m.emit(op::U_LESS_THAN, flag, &if add { [r, a] } else { [a, b] });
            if code < 4 {
                *scc = Some(carry);
                return Ok(r);
            }
            let incoming = m.select(u, scc.ok_or("gfx7: undefined SCC")?, one, zero);
            let result = m.emit(operation, u, &[r, incoming]);
            let second = m.emit(
                op::U_LESS_THAN,
                flag,
                &if add { [result, r] } else { [r, incoming] },
            );
            *scc = Some(m.emit(op::LOGICAL_OR, flag, &[carry, second]));
            return Ok(result);
        }
        6..=9 => {
            let cmp = [
                op::S_LESS_THAN,
                op::U_LESS_THAN,
                op::S_GREATER_THAN,
                op::U_GREATER_THAN,
            ][(code - 6) as usize];
            let first = m.emit(cmp, flag, &[a, b]);
            *scc = Some(first);
            return Ok(m.select(u, first, a, b));
        }
        10 => return Ok(m.select(u, scc.ok_or("gfx7: undefined SCC")?, a, b)),
        14 | 16 | 18 | 20 | 22 | 24 | 26 | 28 => {
            let op = match code {
                14 | 20 | 24 => op::BITWISE_AND,
                16 | 22 | 26 => op::BITWISE_OR,
                _ => op::BITWISE_XOR,
            };
            let b = if matches!(code, 20 | 22) {
                m.emit(op::NOT, u, &[b])
            } else {
                b
            };
            let r = m.emit(op, u, &[a, b]);
            if code >= 24 {
                m.emit(op::NOT, u, &[r])
            } else {
                r
            }
        }
        30 | 32 | 34 | 36 => {
            let mask = m.c_u32(31);
            let count = m.emit(op::BITWISE_AND, u, &[b, mask]);
            if code == 36 {
                let width = m.emit(op::BITWISE_AND, u, &[a, mask]);
                let end = m.emit(op::SHIFT_LEFT_LOGICAL, u, &[one, width]);
                let bits = m.emit(op::I_SUB, u, &[end, one]);
                return Ok(m.emit(op::SHIFT_LEFT_LOGICAL, u, &[bits, count]));
            }
            let op = match code {
                30 => op::SHIFT_LEFT_LOGICAL,
                32 => op::SHIFT_RIGHT_LOGICAL,
                _ => op::SHIFT_RIGHT_ARITHMETIC,
            };
            m.emit(op, u, &[a, count])
        }
        38 => return Ok(m.emit(op::I_MUL, u, &[a, b])),
        44 => {
            let r = m.emit(op::I_SUB, u, &[a, b]);
            let negative = m.emit(op::S_LESS_THAN, flag, &[r, zero]);
            let negated = m.emit(op::I_SUB, u, &[zero, r]);
            m.select(u, negative, negated, r)
        }
        _ => return Err(format!("gfx7: unsupported SOP2 opcode {code:#x}")),
    };
    *scc = Some(m.emit(op::I_NOT_EQUAL, flag, &[value, zero]));
    Ok(value)
}
