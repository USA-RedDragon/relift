//! Sea Islands §§3.6.1, 3.7, 6.2.4 and 13. Compare M0 directly to the
//! displacement of each allocated register, never a wrapping base + M0.
//! A source not known to be initialized or an unallocated target faults
//! the dispatch rather than inventing a register value.
use super::{EXEC_LO, Res, Tx, fault, op, stop};

pub(super) fn index(t: &mut Tx, word: u32, known: &[bool; 128], literal: Option<u32>) -> Res<()> {
    let mut operand = |src: u8| match src {
        0..=127 if known[src as usize] => Ok(t.sreg(src.into())),
        128..=192 => Ok(t.cu(u32::from(src) - 128)),
        193..=208 => Ok(t.cu(192u32.wrapping_sub(src.into()))),
        240..=247 => {
            Ok(t.cu([0.5f32, -0.5, 1., -1., 2., -2., 4., -4.][usize::from(src - 240)].to_bits()))
        }
        255 if literal.is_some() => Ok(t.cu(literal.unwrap())),
        _ => stop("undefined M0 input"),
    };
    let a = operand(word as u8)?;
    let value = if word >> 16 == 0x807c {
        let b = operand((word >> 8) as u8)?;
        let sum = t.op(op::I_ADD, a, b);
        let carry = t.test(op::U_LESS_THAN, sum, a);
        t.set_scc(carry);
        sum
    } else {
        a
    };
    t.set_sreg(124, value);
    Ok(())
}

fn guard(t: &mut Tx, valid: u32, bit: u32) {
    let bits = t.selk(valid, 0, bit);
    t.fault(bits);
}

pub(super) fn scalar(
    t: &mut Tx,
    word: u32,
    count: u32,
    known: &mut [bool; 128],
    full: &mut [bool; 64],
) -> Res<()> {
    let dst = (word >> 16) & 127;
    let src = word & 255;
    let code = (word >> 8) & 255;
    let width = 1 + (code & 1);
    if !known[124]
        || src + width > count
        || dst + width > count
        || !(src | dst).is_multiple_of(width)
    {
        return stop("undefined M0, unallocated or odd relative SGPR");
    }
    let m = t.sreg(124);
    if code < 48 {
        let mut data = [t.cu(0); 2];
        let mut found = t.m.c_bool(false);
        for at in (src..=count - width).step_by(width as usize) {
            if !known[at as usize..(at + width) as usize].iter().all(|&x| x) {
                continue;
            }
            let hit = t.testk(op::I_EQUAL, m, at - src);
            found = t.or_b(found, hit);
            for j in 0..width {
                let v = t.sreg(at + j);
                data[j as usize] = t.sel(hit, v, data[j as usize]);
            }
        }
        guard(t, found, fault::SGPR_INDEX);
        for j in 0..width {
            t.set_sreg(dst + j, data[j as usize]);
            known[(dst + j) as usize] = true;
        }
        full[dst as usize / 2] = false;
    } else {
        if !known[src as usize..(src + width) as usize]
            .iter()
            .all(|&x| x)
        {
            return stop("undefined relative SGPR data");
        }
        let data = [t.sreg(src), if width == 2 { t.sreg(src + 1) } else { 0 }];
        let mut found = t.m.c_bool(false);
        for at in (dst..=count - width).step_by(width as usize) {
            let hit = t.testk(op::I_EQUAL, m, at - dst);
            found = t.or_b(found, hit);
            for j in 0..width {
                let old = t.sreg(at + j);
                let v = t.sel(hit, data[j as usize], old);
                t.set_sreg(at + j, v);
            }
            full[at as usize / 2] = false;
        }
        guard(t, found, fault::SGPR_INDEX);
    }
    Ok(())
}

pub(super) fn vector(
    t: &mut Tx,
    word: u32,
    args: Option<u32>,
    count: u32,
    known: &mut [bool; 256],
    full: bool,
) -> Res<()> {
    let (code, dst, src) = if word >> 26 == 0x34 {
        let Some(args) = args else {
            return stop("missing relative VOP3 operands");
        };
        if word & 0x1ff00 != 0 || args & !511 != 0 {
            return stop("relative VOP3 modifiers or extra sources");
        }
        (((word >> 17) & 511) - 384, word & 255, args)
    } else {
        ((word >> 9) & 255, (word >> 17) & 255, word & 511)
    };
    if src < 256 || src - 256 >= count || dst >= count || dst == 0 {
        return stop("relative VGPR outside bank or reserved lane index");
    }
    let src = src - 256;
    let read = code != 66;
    let write = code != 67;
    let m = t.sreg(124);
    let exec = t.sreg(EXEC_LO);
    let mut found = t.m.c_bool(false);
    let mut choices = Vec::new();
    let limit = count - if write { dst } else { 0 };
    for i in 0..limit {
        let from = if read { src + i } else { src };
        if from >= count || !known[from as usize] {
            continue;
        }
        let hit = t.testk(op::I_EQUAL, m, i);
        found = t.or_b(found, hit);
        choices.push((hit, from, if write { dst + i } else { dst }));
    }
    t.lanes(exec, |t, lane| {
        guard(t, found, fault::VGPR);
        let mut value = t.cu(0);
        for &(hit, from, _) in &choices {
            let v = t.vreg(from, lane);
            value = t.sel(hit, v, value);
        }
        if write {
            for &(hit, _, to) in &choices {
                let old = t.vreg(to, lane);
                let v = t.sel(hit, value, old);
                t.set_vreg(to, lane, v);
            }
        } else {
            t.set_vreg(dst, lane, value);
        }
        Ok(())
    })?;
    if !write {
        known[dst as usize] |= full;
    }
    Ok(())
}
