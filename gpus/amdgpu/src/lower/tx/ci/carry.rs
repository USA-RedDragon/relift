use super::{EXEC_LO, Res, Tx, VCC_LO, compare::Input, op, stop};

fn pair(reg: u32) -> bool {
    reg.is_multiple_of(2) && matches!(reg, 0..=102 | VCC_LO | EXEC_LO)
}

pub(super) fn emit(
    t: &mut Tx,
    word: u32,
    extra: Option<u32>,
    scalar: &[bool; 128],
    vector: &[bool; 256],
) -> Res<(usize, usize)> {
    let long = word >> 26 == 0x34;
    let code = if long { word >> 17 & 255 } else { word >> 25 };
    let carry = code >= 0x28;
    let (dst, mask, a, b, cin, literal) = if long {
        let Some(args) = extra else {
            return stop("truncated VOP3b carry");
        };
        let mask = word >> 8 & 127;
        if word & 0x18000 != 0 || !pair(mask) || args >> 27 != 0 || (!carry && args >> 18 != 0) {
            return stop("invalid VOP3b carry fields");
        }
        (
            word & 255,
            mask,
            args & 511,
            (args >> 9) & 511,
            args >> 18,
            None,
        )
    } else {
        (
            (word >> 17) & 255,
            VCC_LO,
            word & 511,
            256 + ((word >> 9) & 255),
            VCC_LO,
            extra,
        )
    };
    if dst == 0 {
        return stop("carry destination overwrites lane index");
    }
    if carry && (!pair(cin) || !scalar[cin as usize] || !scalar[cin as usize + 1]) {
        return stop("invalid carry input mask");
    }
    let x = Input::decode(a, false, false, literal, scalar, vector)?;
    let y = Input::decode(b, false, false, None, scalar, vector)?;
    if matches!((x, y), (Input::Scalar(_), Input::Scalar(_))) && a != b {
        return stop("multiple scalar carry sources");
    }
    let (x, y) = if matches!(code, 0x27 | 0x2a) {
        (y, x)
    } else {
        (x, y)
    };
    let exec = t.sreg(EXEC_LO);
    let zero = t.cu(0);
    let low = t.var(0);
    let high = t.var(0);
    t.lanes(exec, |t, lane| {
        let input = if carry {
            let lo = t.sreg(cin);
            let hi = t.sreg(cin + 1);
            let part = t.lane_word(lo, hi, lane);
            let shift = t.bit_index(lane);
            let bits = t.op(op::SHIFT_RIGHT_LOGICAL, part, shift);
            t.opk(op::BITWISE_AND, bits, 1)
        } else {
            zero
        };
        let a = x.load(t, lane, false);
        let b = y.load(t, lane, false);
        let left = t.zext(a);
        let right = t.zext(b);
        let input = t.zext(input);
        let right = t.op64(op::I_ADD, right, input);
        let arithmetic = if matches!(code, 0x25 | 0x28) {
            op::I_ADD
        } else {
            op::I_SUB
        };
        let bits = t.op64(arithmetic, left, right);
        let value = t.lo(bits);
        let upper = t.hi(bits);
        let flag = t.nz(upper);
        t.set_vreg(dst, lane, value);
        t.accumulate_bit(low, Some(high), zero, lane, flag);
        Ok(())
    })?;
    for (i, reg) in [(0, low), (1, high)] {
        let value = t.ld(reg);
        t.set_sreg(mask + i, value);
    }
    Ok((dst as usize, mask as usize))
}
