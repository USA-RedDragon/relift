use super::{EXEC_LO, Res, Tx, VCC_LO, compare::Input, op, stop};

pub(super) fn emit(
    t: &mut Tx,
    word: u32,
    literal: Option<u32>,
    scalar: &[bool; 128],
    scc: bool,
) -> Res<usize> {
    let opcode = (word >> 8) & 255;
    let dst = (word >> 16) & 127;
    let src = word & 255;
    if !dst.is_multiple_of(2) || !matches!(dst, 0..=102 | VCC_LO) {
        return stop("invalid SAVEEXEC destination");
    }
    let zero = t.cu(0);
    let input = match src {
        251 | 252 => {
            let reg = if src == 251 { VCC_LO } else { EXEC_LO };
            if !scalar[reg as usize] || !scalar[reg as usize + 1] {
                return stop("undefined SAVEEXEC mask");
            }
            let both = t.mask_union(reg);
            let empty = t.testk(op::I_EQUAL, both, 0);
            let value = t.bit(empty);
            t.zext(value)
        }
        253 if scc => {
            let value = t.scc();
            t.zext(value)
        }
        _ => Input::decode(src, true, false, literal, scalar, &[false; 256])?.load(t, zero, true),
    };
    let lo = t.sreg(EXEC_LO);
    let hi = t.sreg(EXEC_LO + 1);
    let old = t.pair(lo, hi);
    let rhs = if matches!(opcode, 0x27 | 0x28) {
        t.not64(old)
    } else {
        old
    };
    let operation = match opcode {
        0x24 | 0x27 | 0x29 => op::BITWISE_AND,
        0x25 | 0x28 | 0x2a => op::BITWISE_OR,
        _ => op::BITWISE_XOR,
    };
    let bits = t.op64(operation, input, rhs);
    let new = if opcode >= 0x29 { t.not64(bits) } else { bits };
    let low = t.lo(new);
    let high = t.hi(new);
    let flag = t.testk64(op::I_NOT_EQUAL, new, 0);
    t.set_sreg(dst, lo);
    t.set_sreg(dst + 1, hi);
    t.set_sreg(EXEC_LO, low);
    t.set_sreg(EXEC_LO + 1, high);
    t.set_scc(flag);
    Ok(dst as usize)
}
