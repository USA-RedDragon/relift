//! A single lane exchange and dot loop per straight-line run on narrow hosts.
//! Each iteration executes the intervening instructions, then selects the four
//! register numbers for the common HMMA. The selection is uniform on Shared;
//! Simt runs it once per emulated warp, outside the collect and replay loops.
use super::{Ctx, Inst, Res, op, reg_of};
use crate::translate::FUNCTION;
use std::ops::Range;

impl Ctx {
    /// A whole-bank null store becomes thousands of scalar stores on software drivers.
    pub(crate) fn clear_matrix_bank(&mut self, bank: u32) {
        let u = self.u32t();
        let bt = self.boolt();
        let zero = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let count = self.m.c_u32(259);
        let elem = if self.iface.host.warp == super::WarpPath::Simt {
            self.m.t_array(u, 32)
        } else {
            u
        };
        let ptr = self.m.t_ptr(FUNCTION, elem);
        let value = self.m.c_null(elem);
        let [entry, head, body, cont, end, next] = [(); 6].map(|_| self.m.id());
        self.m.emit_void(op::BRANCH, &[entry]);
        self.m.emit_void(op::LABEL, &[entry]);
        self.m.emit_void(op::BRANCH, &[head]);
        self.m.emit_void(op::LABEL, &[head]);
        let iter = self.m.emit(op::PHI, u, &[zero, entry, next, cont]);
        self.m.emit_void(op::LOOP_MERGE, &[end, cont, 2]);
        self.m.emit_void(op::BRANCH, &[body]);
        self.m.emit_void(op::LABEL, &[body]);
        let p = self.m.emit(op::ACCESS_CHAIN, ptr, &[bank, iter]);
        self.m.emit_void(op::STORE, &[p, value]);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        self.m.emit_void(op::I_ADD, &[u, next, iter, one]);
        let more = self.m.emit(op::U_LESS_THAN, bt, &[next, count]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[more, head, end]);
        self.m.emit_void(op::LABEL, &[end]);
    }

    pub(crate) fn matrix_ptr(&mut self, bank: u32, index: u32) -> u32 {
        let u = self.u32t();
        let p = self.m.t_ptr(FUNCTION, u);
        if let Some(s) = &self.simt {
            self.m.emit(op::ACCESS_CHAIN, p, &[bank, index, s.lane])
        } else {
            self.m.emit(op::ACCESS_CHAIN, p, &[bank, index])
        }
    }
    pub(super) fn matrix_step(&mut self, bank: u32, args: u32, k16: bool) -> Res<()> {
        let u = self.u32t();
        let width = self.m.c_u32(8);
        let [d, a, b, c] = [0, 8, 16, 24].map(|off| {
            let off = self.m.c_u32(off);
            self.m.emit(op::BIT_FIELD_U_EXTRACT, u, &[args, off, width])
        });
        let mut load = |base, n| {
            (0..n)
                .map(|k| {
                    let idx = self.mk(op::I_ADD, base, k);
                    let p = self.matrix_ptr(bank, idx);
                    self.m.emit(op::LOAD, u, &[p])
                })
                .collect::<Vec<_>>()
        };
        let a = load(a, if k16 { 4 } else { 2 });
        let b = load(b, if k16 { 2 } else { 1 });
        let c = load(c, 2);
        let out = self.hmma_body(&a, &b, &c);
        for (k, v) in out.into_iter().enumerate() {
            let idx = self.mk(op::I_ADD, d, k as u32);
            let p = self.matrix_ptr(bank, idx);
            self.m.emit_void(op::STORE, &[p, v]);
        }
        Ok(())
    }
}

pub(crate) fn run(
    c: &mut Ctx,
    insts: &[Inst],
    range: Range<usize>,
    mut emit: impl FnMut(&mut Ctx, Range<usize>) -> Res<()>,
) -> Res<()> {
    if c.matrix_bank.is_none() {
        return emit(c, range);
    }
    let mut shape = None;
    let mut members = Vec::new();
    for k in range.clone() {
        let i = &insts[k];
        if i.mnemonic != "HMMA"
            || i.guard.is_some()
            || i.ops.len() != 4
            || i.mods
                .iter()
                .any(|m| !matches!(*m, "1688" | "16816" | "F16"))
        {
            continue;
        }
        let k16 = i.mods.contains(&"16816");
        let mut regs = [0; 4];
        for (r, o) in regs.iter_mut().zip(&i.ops) {
            *r = reg_of(o)?;
        }
        if regs[0] >= 254 || regs[1..].iter().any(|&r| r != 255 && r > 251) {
            continue;
        }
        if *shape.get_or_insert(k16) == k16 {
            members.push((k, u32::from_le_bytes(regs)));
        }
    }
    if members.len() < 2 || members.len() > 30000 {
        return emit(c, range);
    }
    let first = members[0].0;
    emit(c, range.start..first)?;
    let u = c.u32t();
    let bt = c.boolt();
    let zero = c.m.c_u32(0);
    let one = c.m.c_u32(1);
    let count = c.m.c_u32(members.len() as u32);
    let [entry, head, body, join, cont, end, next] = [(); 7].map(|_| c.m.id());
    c.m.emit_void(op::BRANCH, &[entry]);
    c.m.emit_void(op::LABEL, &[entry]);
    c.m.emit_void(op::BRANCH, &[head]);
    c.m.emit_void(op::LABEL, &[head]);
    let iter = c.m.emit(op::PHI, u, &[zero, entry, next, cont]);
    c.m.emit_void(op::LOOP_MERGE, &[end, cont, 2]);
    c.m.emit_void(op::BRANCH, &[body]);
    c.m.emit_void(op::LABEL, &[body]);
    let mut sw = vec![iter, join];
    let mut cases = Vec::new();
    let mut start = first;
    let mut selectors = Vec::with_capacity(members.len());
    for (index, &(k, packed)) in members.iter().enumerate() {
        selectors.push(c.m.c_u32(packed));
        if start != k {
            let label = c.m.id();
            cases.push((label, start..k));
            sw.extend([index as u32, label]);
        }
        start = k + 1;
    }
    if !cases.is_empty() {
        c.m.emit_void(op::SELECTION_MERGE, &[join, 0]);
        c.m.emit_void(op::SWITCH, &sw);
        for (label, part) in cases {
            c.m.emit_void(op::LABEL, &[label]);
            emit(c, part)?;
            c.m.emit_void(op::BRANCH, &[join]);
        }
        c.m.emit_void(op::LABEL, &[join]);
    }
    const PRIVATE: u32 = 6;
    let arr = c.m.t_array(u, selectors.len() as u32);
    let init = c.m.c_composite(arr, &selectors);
    let ptr = c.m.t_ptr(PRIVATE, arr);
    let table = c.m.id();
    crate::spirv::inst(&mut c.m.types, op::VARIABLE, &[ptr, table, PRIVATE, init]);
    c.globals.push(table);
    let p = c.m.t_ptr(PRIVATE, u);
    let at = c.m.emit(op::ACCESS_CHAIN, p, &[table, iter]);
    c.matrix_args = Some(c.m.emit(op::LOAD, u, &[at]));
    emit(c, first..first + 1)?;
    c.matrix_args = None;
    c.m.emit_void(op::BRANCH, &[cont]);
    c.m.emit_void(op::LABEL, &[cont]);
    c.m.emit_void(op::I_ADD, &[u, next, iter, one]);
    let more = c.m.emit(op::U_LESS_THAN, bt, &[next, count]);
    c.m.emit_void(op::BRANCH_CONDITIONAL, &[more, head, end]);
    c.m.emit_void(op::LABEL, &[end]);
    emit(c, start..range.end)
}
