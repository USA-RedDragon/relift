//! Arbitrary Maxwell entry points share one dispatch loop. PC is a byte
//! address, not an SM86 instruction index. Every arm ends at the selection
//! merge or leaves the loop; no cloning by predecessor or stack history.
use super::super::{
    io,
    pseudo::{MXFAULT, maxwell_address},
};
use super::{Code, Ctx, Res, bad, bra_target, op};
use crate::{Inst, Operand};

fn address(k: usize) -> u32 {
    maxwell_address(k) as u32
}

fn taken(c: &mut Ctx, i: &Inst) -> Res<u32> {
    let b = c.boolt();
    let mut yes = c.m.c_bool(true);
    for p in i
        .guard
        .iter()
        .chain(&i.ops)
        .filter(|p| matches!(p, Operand::Pred(..) | Operand::UPred(..)))
    {
        let cond = c.pred_operand(p)?;
        yes = c.m.emit(op::LOGICAL_AND, b, &[yes, cond]);
    }
    Ok(yes)
}

fn require(c: &mut Ctx, valid: u32, at: u32, word: u64, exit: u32) {
    let trap = c.m.id();
    let ok = c.m.id();
    c.m.emit_void(op::SELECTION_MERGE, &[ok, 0]);
    c.m.emit_void(op::BRANCH_CONDITIONAL, &[valid, ok, trap]);
    c.m.emit_void(op::LABEL, &[trap]);
    c.report_fault(at, word);
    c.m.emit_void(op::BRANCH, &[exit]);
    c.m.emit_void(op::LABEL, &[ok]);
}

const DEPTH: u32 = 64;
const PRIVATE: u32 = 6;

struct Stack {
    depth: u32,
    entries: u32,
}

impl Stack {
    fn new(c: &mut Ctx) -> Self {
        let u = c.u32t();
        let array = c.m.t_array(u, DEPTH);
        let ptr = c.m.t_ptr(PRIVATE, array);
        let entries = c.m.global(ptr, PRIVATE);
        c.globals.push(entries);
        let depth = c.m.id();
        c.locals.push(depth);
        Self { depth, entries }
    }

    fn step(&self, c: &mut Ctx, i: &Inst, at: u32, exit: u32) -> Res<u32> {
        let u = c.u32t();
        let b = c.boolt();
        let ptr = c.m.t_ptr(PRIVATE, u);
        let one = c.m.c_u32(1);
        let depth = c.m.emit(op::LOAD, u, &[self.depth]);
        if i.mnemonic == "MXPUSH" {
            let [Operand::Hex(word), Operand::Hex(entry), Operand::Hex(next)] = i.ops.as_slice()
            else {
                return bad("Maxwell push operands");
            };
            let limit = c.m.c_u32(DEPTH);
            let valid = c.m.emit(op::U_LESS_THAN, b, &[depth, limit]);
            require(c, valid, at, *word, exit);
            let p = c.m.emit(op::ACCESS_CHAIN, ptr, &[self.entries, depth]);
            let value = c.m.c_u32(*entry as u32);
            c.m.emit_void(op::STORE, &[p, value]);
            let top = c.m.emit(op::I_ADD, u, &[depth, one]);
            c.m.emit_void(op::STORE, &[self.depth, top]);
            return Ok(c.m.c_u32(*next as u32));
        }
        let [Operand::Hex(word), Operand::Hex(kind), ..] = i.ops.as_slice() else {
            return bad("Maxwell pop operands");
        };
        let zero = c.m.c_u32(0);
        let valid = c.m.emit(op::I_NOT_EQUAL, b, &[depth, zero]);
        require(c, valid, at, *word, exit);
        let top = c.m.emit(op::I_SUB, u, &[depth, one]);
        c.m.emit_void(op::STORE, &[self.depth, top]);
        let p = c.m.emit(op::ACCESS_CHAIN, ptr, &[self.entries, top]);
        let entry = c.m.emit(op::LOAD, u, &[p]);
        let mask = c.m.c_u32(7);
        let actual = c.m.emit(op::BITWISE_AND, u, &[entry, mask]);
        let want = c.m.c_u32(*kind as u32);
        let matched = c.m.emit(op::I_EQUAL, b, &[actual, want]);
        let dst = c.m.emit(op::I_SUB, u, &[entry, actual]);
        let retry = c.m.c_u32(at);
        Ok(c.select(u, matched, dst, retry))
    }
}

pub(crate) fn emit(c: &mut Ctx, code: &Code, first: u32) -> Res<()> {
    io::prescan(c, &code.insts);
    let n = code.insts.len();
    let u = c.u32t();
    let b = c.boolt();
    let pc = c.m.id();
    c.locals.push(pc);
    let mut stack = None;
    let head = c.m.id();
    let body = c.m.id();
    let cont = c.m.id();
    let exit = c.m.id();
    let join = c.m.id();
    c.m.emit_void(op::LABEL, &[first]);
    let start = c.m.c_u32(address(0));
    c.m.emit_void(op::STORE, &[pc, start]);
    c.m.emit_void(op::BRANCH, &[head]);
    c.m.emit_void(op::LABEL, &[head]);
    c.m.emit_void(op::LOOP_MERGE, &[exit, cont, 0]);
    c.m.emit_void(op::BRANCH, &[body]);
    c.m.emit_void(op::LABEL, &[body]);
    let sel = c.m.emit(op::LOAD, u, &[pc]);
    let done = c.m.id();
    let mut cases = vec![sel, done];
    for k in 0..n {
        cases.extend([address(k), c.m.id()]);
    }
    if cases.len() >= u16::MAX as usize {
        return bad("Maxwell dispatch exceeds OpSwitch word count");
    }
    c.m.emit_void(op::SELECTION_MERGE, &[join, 0]);
    c.m.emit_void(op::SWITCH, &cases);
    c.m.emit_void(op::LABEL, &[done]);
    c.m.emit_void(op::BRANCH, &[exit]);
    for (k, i) in code.insts.iter().enumerate() {
        c.m.emit_void(op::LABEL, &[cases[3 + 2 * k]]);
        let fall = c.m.c_u32(address(k + 1));
        let next = match i.mnemonic {
            "MXGETCRS" | "MXSETCRS" => {
                let [Operand::Reg(r, _), Operand::Hex(word)] = i.ops.as_slice() else {
                    return bad("Maxwell CRS operands");
                };
                let stack = stack.get_or_insert_with(|| Stack::new(c));
                let depth = c.m.emit(op::LOAD, u, &[stack.depth]);
                if i.mnemonic == "MXGETCRS" {
                    c.store_reg(*r, depth);
                } else {
                    let saved = c.load_reg(*r);
                    let valid = c.m.emit(op::U_LESS_THAN_EQUAL, b, &[saved, depth]);
                    require(c, valid, address(k), *word, exit);
                    c.m.emit_void(op::STORE, &[stack.depth, saved]);
                }
                fall
            }
            "MXPUSH" | "MXPOP" => {
                let stack = stack.get_or_insert_with(|| Stack::new(c));
                let on = taken(c, i)?;
                let step = c.m.id();
                let after = c.m.id();
                c.m.emit_void(op::STORE, &[pc, fall]);
                c.m.emit_void(op::SELECTION_MERGE, &[after, 0]);
                c.m.emit_void(op::BRANCH_CONDITIONAL, &[on, step, after]);
                c.m.emit_void(op::LABEL, &[step]);
                let next = stack.step(c, i, address(k), exit)?;
                c.m.emit_void(op::STORE, &[pc, next]);
                c.m.emit_void(op::BRANCH, &[after]);
                c.m.emit_void(op::LABEL, &[after]);
                c.m.emit_void(op::BRANCH, &[join]);
                continue;
            }
            "BRX" => {
                let [Operand::Reg(r, _), Operand::Hex(word), ..] = i.ops.as_slice() else {
                    return bad("Maxwell dispatch BRX operands");
                };
                let on = taken(c, i)?;
                let reg = c.load_reg(*r);
                let base =
                    c.m.c_u32((address(k) + 8).wrapping_add(i.fields.offset as u32));
                let target = c.m.emit(op::I_ADD, u, &[reg, base]);
                let target = c.select(u, on, target, fall);
                let mask = c.m.c_u32(31);
                let zero = c.m.c_u32(0);
                let eight = c.m.c_u32(8);
                let slot = c.m.emit(op::BITWISE_AND, u, &[target, mask]);
                let sched = c.m.emit(op::I_EQUAL, b, &[slot, zero]);
                let skip = c.select(u, sched, eight, zero);
                let dst = c.m.emit(op::I_ADD, u, &[target, skip]);
                let mask = c.m.c_u32(7);
                let limit = c.m.c_u32(address(n));
                let low = c.m.emit(op::BITWISE_AND, u, &[dst, mask]);
                let aligned = c.m.emit(op::I_EQUAL, b, &[low, zero]);
                let inside = c.m.emit(op::U_LESS_THAN, b, &[dst, limit]);
                let valid = c.m.emit(op::LOGICAL_AND, b, &[aligned, inside]);
                require(c, valid, address(k), *word, exit);
                dst
            }
            "BRA" => {
                let on = taken(c, i)?;
                let target = c.m.c_u32(address(bra_target(i, n)?));
                c.select(u, on, target, fall)
            }
            "EXIT" | "BPT" if i.mnemonic == "EXIT" || i.has(MXFAULT) => {
                let on = taken(c, i)?;
                if i.has(MXFAULT) {
                    c.guarded(i, k as u64 * 16)?;
                }
                let off = c.m.c_u32(u32::MAX);
                c.select(u, on, off, fall)
            }
            _ => {
                c.guarded(i, k as u64 * 16)?;
                fall
            }
        };
        c.m.emit_void(op::STORE, &[pc, next]);
        c.m.emit_void(op::BRANCH, &[join]);
    }
    c.m.emit_void(op::LABEL, &[join]);
    c.m.emit_void(op::BRANCH, &[cont]);
    c.m.emit_void(op::LABEL, &[cont]);
    c.m.emit_void(op::BRANCH, &[head]);
    c.m.emit_void(op::LABEL, &[exit]);
    c.epilogue();
    c.m.emit_void(op::RETURN, &[]);
    Ok(())
}
