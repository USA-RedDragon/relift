use super::super::{STORAGE_FUNCTION, inst};
use super::{EXEC_LO, Res, Tx, fault, op, stop};

const WORDS: u32 = 128;

fn ptr(t: &mut Tx, var: u32, index: u32) -> u32 {
    let pt = t.m.t_ptr(STORAGE_FUNCTION, t.u32t);
    t.m.emit(op::ACCESS_CHAIN, pt, &[var, index])
}

fn aligned(t: &mut Tx, addr: u32) -> u32 {
    let low = t.opk(op::BITWISE_AND, addr, 3);
    t.testk(op::I_EQUAL, low, 0)
}

pub(super) fn write(t: &mut Tx, offset: u32, args: u32, vector: &[bool; 256]) -> Res<()> {
    let addr = args & 255;
    let data = (args >> 8) & 255;
    if args >> 16 != 0 || !vector[addr as usize] || !vector[data as usize] {
        return stop("invalid DS_WRITE_B32 operands");
    }
    let (var, _) = *t.lds.get_or_insert_with(|| {
        let ty = t.m.t_array(t.u32t, WORDS);
        let pt = t.m.t_ptr(STORAGE_FUNCTION, ty);
        let v = t.m.id();
        inst(&mut t.prologue, op::VARIABLE, &[pt, v, STORAGE_FUNCTION]);
        (v, WORDS)
    });
    t.begin_lds(WORDS, true);
    let m0 = t.sreg(124);
    let limit = t.opk(op::BITWISE_AND, m0, 0xffff);
    let exec = t.sreg(EXEC_LO);
    t.lanes(exec, |t, lane| {
        let base = t.vreg(addr, lane);
        let address = t.opk(op::I_ADD, base, offset);
        let no_wrap = t.test(op::U_GREATER_THAN_EQUAL, address, base);
        let valid = aligned(t, address);
        let within = t.testk(op::U_LESS_THAN, address, WORDS * 4);
        let end = t.opk(op::I_ADD, address, 3);
        let allowed = t.test(op::U_LESS_THAN, end, limit);
        let a = t.and_b(no_wrap, valid);
        let b = t.and_b(within, allowed);
        let ok = t.and_b(a, b);
        let bad = t.not_b(ok);
        t.fault_if(bad, fault::LDS_BOUNDS);
        t.when(ok, |t| {
            let index = t.opk(op::SHIFT_RIGHT_LOGICAL, address, 2);
            let ready = t.check_lds(index, true);
            t.when(ready, |t| {
                let p = ptr(t, var, index);
                let value = t.vreg(data, lane);
                t.st(p, value);
                Ok(())
            })
        })
    })
}

pub(super) fn direct(t: &mut Tx) -> Res<u32> {
    let Some((var, _)) = t.lds else {
        return stop("LDS_DIRECT requires DS_WRITE_B32");
    };
    let result = t.var(0);
    let mask = t.mask_union(EXEC_LO);
    let active = t.nz(mask);
    t.when(active, |t| {
        let m0 = t.sreg(124);
        let addr = t.opk(op::BITWISE_AND, m0, 0xffff);
        let kind = t.opk(op::SHIFT_RIGHT_LOGICAL, m0, 16);
        let valid = aligned(t, addr);
        let within = t.testk(op::U_LESS_THAN, addr, WORDS * 4);
        let ok = t.and_b(valid, within);
        let bad = t.not_b(ok);
        t.fault_if(bad, fault::LDS_BOUNDS);
        let unsigned = t.testk(op::U_LESS_THAN_EQUAL, kind, 2);
        let signed = t.opk(op::BITWISE_AND, kind, !1);
        let small = t.testk(op::I_EQUAL, signed, 4);
        let known = t.or_b(unsigned, small);
        let reserved = t.not_b(known);
        t.fault_if(reserved, fault::RESOURCE);
        let read = t.and_b(ok, known);
        t.when(read, |t| {
            let index = t.opk(op::SHIFT_RIGHT_LOGICAL, addr, 2);
            let ready = t.check_lds(index, false);
            t.when(ready, |t| {
                let p = ptr(t, var, index);
                let value = t.ld(p);
                let byte = t.opk(op::BITWISE_AND, kind, 1);
                let half = t.nz(byte);
                let shift = t.selk(half, 16, 24);
                let left = t.op(op::SHIFT_LEFT_LOGICAL, value, shift);
                let sx = t.op(op::SHIFT_RIGHT_ARITHMETIC, left, shift);
                let zx = t.op(op::SHIFT_RIGHT_LOGICAL, left, shift);
                let short = t.sel(small, sx, zx);
                let wide = t.testk(op::I_EQUAL, kind, 2);
                let out = t.sel(wide, value, short);
                t.st(result, out);
                Ok(())
            })
        })
    })?;
    Ok(t.ld(result))
}
