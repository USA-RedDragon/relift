use super::{EXEC_LO, Res, Tx, VCC_LO, compare::Input, op, stop};

pub(super) fn opcode(word: u32) -> Option<u32> {
    let code = if word >> 26 == 0x34 {
        (word >> 17) & 511
    } else if word >> 25 == 0x3f && word >> 9 & 255 == 2 {
        0x182
    } else {
        0x100 + (word >> 25)
    };
    matches!(code, 0x100..=0x102 | 0x123 | 0x124 | 0x182).then_some(code)
}

fn first(t: &mut Tx) -> u32 {
    let lo = t.sreg(EXEC_LO);
    let hi = t.sreg(EXEC_LO + 1);
    let low = t.lsb(lo);
    let high = t.lsb(hi);
    let upper = t.opk(op::I_ADD, high, 32);
    let zero = t.cu(0);
    let any_hi = t.nz(hi);
    let fallback = t.sel(any_hi, upper, zero);
    let any_lo = t.nz(lo);
    t.sel(any_lo, low, fallback)
}

fn modify(t: &mut Tx, mut x: u32, abs: bool, neg: bool) -> u32 {
    if abs {
        x = t.opk(op::BITWISE_AND, x, 0x7fffffff);
    }
    if neg {
        x = t.opk(op::BITWISE_XOR, x, 0x80000000);
    }
    x
}

pub(super) enum Write {
    Scalar(usize),
    Vector(usize),
    OneLane,
}

pub(super) fn emit(
    t: &mut Tx,
    code: u32,
    word: u32,
    extra: Option<u32>,
    scalar: &[bool; 128],
    vector: &[bool; 256],
) -> Res<Write> {
    let long = word >> 26 == 0x34;
    let select = code == 0x100;
    let (dst, a, b, mask, abs, neg, literal) = if long {
        let Some(args) = extra else {
            return stop("truncated lane instruction");
        };
        if word & 0x1fc00 != 0
            || args & 0x98000000 != 0
            || (!select && (word & 0x300 != 0 || args >> 18 != 0))
            || (code == 0x182 && args >> 9 != 0)
        {
            return stop("invalid lane modifiers or extra operands");
        }
        (
            word & 255,
            args & 511,
            (args >> 9) & 511,
            (args >> 18) & 511,
            (word >> 8) & 3,
            args >> 29,
            None,
        )
    } else {
        let src = (word >> 9) & 255;
        let b = if matches!(code, 0x101 | 0x102) {
            src
        } else {
            src + 256
        };
        ((word >> 17) & 255, word & 511, b, VCC_LO, 0, 0, extra)
    };
    if a == 254 {
        return stop("LDS_DIRECT requires launch LDS");
    }
    let x = Input::decode(a, false, false, literal, scalar, vector)?;
    if matches!(code, 0x101 | 0x102 | 0x182) {
        let lane = if code == 0x182 {
            first(t)
        } else {
            if !matches!(b, 0..=103 | 106..=107 | 124 | 128..=208) {
                return stop("invalid lane selector");
            }
            let selector = Input::decode(b, false, false, None, scalar, vector)?;
            let zero = t.cu(0);
            let v = selector.load(t, zero, false);
            t.opk(op::BITWISE_AND, v, 63)
        };
        if code == 0x102 {
            if dst == 0 || matches!(x, Input::Vector(_)) || (a < 124 && b < 124 && a != b) {
                return stop("invalid WRITELANE operands");
            }
            let value = x.load(t, lane, false);
            t.set_vreg(dst, lane, value);
            return Ok(Write::OneLane);
        }
        if !matches!(x, Input::Vector(_)) || !matches!(dst, 0..=103 | 106..=107 | 124) {
            return stop("invalid lane read operands");
        }
        let value = x.load(t, lane, false);
        t.set_sreg(dst, value);
        return Ok(Write::Scalar(dst as usize));
    }
    let y = Input::decode(b, false, false, None, scalar, vector)?;
    if dst == 0 || (matches!((x, y), (Input::Scalar(_), Input::Scalar(_))) && a != b) {
        return stop("invalid vector mask operands");
    }
    if select
        && (!mask.is_multiple_of(2)
            || !matches!(mask, 0..=102 | VCC_LO | EXEC_LO)
            || scalar[mask as usize..mask as usize + 2].contains(&false))
    {
        return stop("invalid CNDMASK pair");
    }
    let exec = t.sreg(EXEC_LO);
    t.lanes(exec, |t, lane| {
        let lhs = x.load(t, lane, false);
        let rhs = y.load(t, lane, false);
        let index = t.bit_index(lane);
        let one = t.cu(1);
        let bit = t.op(op::SHIFT_LEFT_LOGICAL, one, index);
        let result = if select {
            let low = t.sreg(mask);
            let high = t.sreg(mask + 1);
            let half = t.lane_word(low, high, lane);
            let flag = t.op(op::BITWISE_AND, half, bit);
            let yes = t.nz(flag);
            let left = modify(t, lhs, abs & 1 != 0, neg & 1 != 0);
            let right = modify(t, rhs, abs & 2 != 0, neg & 2 != 0);
            t.sel(yes, right, left)
        } else {
            let prior = t.op(op::I_SUB, bit, one);
            let bound = if code == 0x123 {
                let all = t.cu(u32::MAX);
                t.lane_word(prior, all, lane)
            } else {
                let zero = t.cu(0);
                t.lane_word(zero, prior, lane)
            };
            let active = t.op(op::BITWISE_AND, lhs, bound);
            let count = t.un(op::BIT_COUNT, active);
            t.op(op::I_ADD, rhs, count)
        };
        t.set_vreg(dst, lane, result);
        Ok(())
    })?;
    Ok(Write::Vector(dst as usize))
}
