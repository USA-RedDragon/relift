//! Sea Islands ISA 1.3, tables 13-4 and 13-5. Keep the 32-bit
//! arithmetic independent of host Int64 support and track SCC in SSA.

use relift_gpu_nv::spirv::{Module, op};

/// Sea Islands table 13-5: a shift reads six bits. Keep both
/// SPIR-V shift counts below 32, even for the unselected half.
pub(super) fn shift(m: &mut Module, code: u32, [lo, hi]: [u32; 2], n: u32) -> [u32; 2] {
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let mask = m.c_u32(31);
    let bit = m.c_u32(32);
    let half = m.emit(op::BITWISE_AND, u, &[n, bit]);
    let large = m.emit(op::I_NOT_EQUAL, flag, &[half, zero]);
    let r = m.emit(op::BITWISE_AND, u, &[n, mask]);
    let neg = m.emit(op::I_SUB, u, &[zero, r]);
    let back = m.emit(op::BITWISE_AND, u, &[neg, mask]);
    let boundary = m.emit(op::I_EQUAL, flag, &[r, zero]);
    let left = code == 31;
    let (a, b, forward, reverse) = if left {
        (lo, hi, op::SHIFT_LEFT_LOGICAL, op::SHIFT_RIGHT_LOGICAL)
    } else {
        (hi, lo, op::SHIFT_RIGHT_LOGICAL, op::SHIFT_LEFT_LOGICAL)
    };
    let signed = code == 35;
    let fill = if signed {
        m.emit(op::SHIFT_RIGHT_ARITHMETIC, u, &[a, mask])
    } else {
        zero
    };
    let outer = m.emit(
        if signed {
            op::SHIFT_RIGHT_ARITHMETIC
        } else {
            forward
        },
        u,
        &[a, r],
    );
    let inner = m.emit(forward, u, &[b, r]);
    let carry = m.emit(reverse, u, &[a, back]);
    let carry = m.select(u, boundary, zero, carry);
    let combined = m.emit(op::BITWISE_OR, u, &[inner, carry]);
    let x = m.select(u, large, fill, outer);
    let y = m.select(u, large, outer, combined);
    if left { [x, y] } else { [y, x] }
}

/// Sea Islands ch. 13, SOP2 39–42. The packed field width has seven
/// bits. Shift the source first, extending past its MSB, then remove
/// everything above the field. Avoid a shift by 64 for empty fields.
fn field(m: &mut Module, code: u32, mut a: [u32; 2], control: u32) -> [u32; 2] {
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let narrow = code < 41;
    let right = if code & 1 == 0 { 35 } else { 33 };
    let mask = m.c_u32(if narrow { 31 } else { 63 });
    let offset = m.emit(op::BITWISE_AND, u, &[control, mask]);
    if narrow && right == 35 {
        a[1] = m.emit(op::SHIFT_RIGHT_ARITHMETIC, u, &[a[0], mask]);
    }
    let start = m.c_u32(16);
    let len = m.c_u32(7);
    let width = m.emit(op::BIT_FIELD_U_EXTRACT, u, &[control, start, len]);
    let empty = m.emit(op::I_EQUAL, flag, &[width, zero]);
    let full = m.c_u32(64);
    let large = m.emit(op::U_GREATER_THAN, flag, &[width, full]);
    let count = m.emit(op::I_SUB, u, &[full, width]);
    let trim = m.select(u, large, zero, count);
    let shifted = shift(m, right, a, offset);
    let aligned = shift(m, 31, shifted, trim);
    shift(m, right, aligned, trim).map(|part| m.select(u, empty, zero, part))
}

pub(super) fn test_bit(m: &mut Module, code: usize, a: [u32; 2], b: u32) -> u32 {
    let u = m.t_u32();
    let flag = m.t_bool();
    let one = m.c_u32(1);
    let zero = m.c_u32(0);
    let value = if code >= 14 {
        shift(m, 33, a, b)[0]
    } else {
        let mask = m.c_u32(31);
        let n = m.emit(op::BITWISE_AND, u, &[mask, b]);
        m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[a[0], n])
    };
    let bit = m.emit(op::BITWISE_AND, u, &[value, one]);
    m.emit(
        op::I_EQUAL,
        flag,
        &[bit, if code & 1 == 0 { zero } else { one }],
    )
}

pub(super) fn wide(
    m: &mut Module,
    code: u32,
    a: [u32; 2],
    b: [u32; 2],
    scc: &mut Option<u32>,
) -> Result<[u32; 2], String> {
    let u = m.t_u32();
    let flag = m.t_bool();
    let zero = m.c_u32(0);
    let result = match code {
        37 => {
            let one = m.c_u32(1);
            let [lo, hi] = shift(m, 31, [one, zero], a[0]);
            let borrow = m.emit(op::I_EQUAL, flag, &[lo, zero]);
            let carry = m.select(u, borrow, one, zero);
            let low = m.emit(op::I_SUB, u, &[lo, one]);
            let high = m.emit(op::I_SUB, u, &[hi, carry]);
            return Ok(shift(m, 31, [low, high], b[0]));
        }
        31 | 33 | 35 => shift(m, code, a, b[0]),
        41 | 42 => field(m, code, a, b[0]),
        _ => [
            emit(m, code - 1, a[0], b[0], scc)?,
            emit(m, code - 1, a[1], b[1], scc)?,
        ],
    };
    if code != 11 {
        let combined = m.emit(op::BITWISE_OR, u, &result);
        *scc = Some(m.emit(op::I_NOT_EQUAL, flag, &[combined, zero]));
    }
    Ok(result)
}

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
        39 | 40 => field(m, code, [a, zero], b)[0],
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
