//! Vector memory instructions: GLOBAL loads and stores (ISA §9.4) and
//! MUBUF dword, byte and short loads and stores on raw buffers (§8.1.5):
//! OOB_SELECT 3, where the SGPR offset counts against NUM_RECORDS.
//! Addresses are byte addresses of the known-answer memory window.

use super::fault;
use super::tx::{EXEC_LO, NULL, Res, Tx, unsupported};
use crate::Inst;
use relift_gpu_nv::spirv::op;

/// What one access moves.
#[derive(Clone, Copy)]
struct Kind {
    load: bool,
    /// Bytes per element (1, 2 or 4).
    size: u32,
    /// Dwords for the DWORD forms, 1 otherwise.
    count: u32,
    signed: bool,
}

fn kind(i: &Inst, prefix: &str) -> Res<Kind> {
    let name = i.name();
    let Some(rest) = name.strip_prefix(prefix) else {
        return unsupported(i, "memory");
    };
    let (load, ty) = if let Some(t) = rest.strip_prefix("LOAD_") {
        (true, t)
    } else if let Some(t) = rest.strip_prefix("STORE_") {
        (false, t)
    } else {
        return unsupported(i, "atomics and cache control");
    };
    let k = |size, count, signed| Kind {
        load,
        size,
        count,
        signed,
    };
    Ok(match (load, ty) {
        (_, "DWORD") => k(4, 1, false),
        (_, "DWORDX2") => k(4, 2, false),
        (_, "DWORDX3") => k(4, 3, false),
        (_, "DWORDX4") => k(4, 4, false),
        (true, "UBYTE") | (false, "BYTE") => k(1, 1, false),
        (true, "SBYTE") => k(1, 1, true),
        (true, "USHORT") | (false, "SHORT") => k(2, 1, false),
        (true, "SSHORT") => k(2, 1, true),
        _ => return unsupported(i, "format, D16 and ADDTID forms"),
    })
}

impl Tx {
    fn mfield(&self, i: &Inst, name: &str) -> Res<u32> {
        match i.field(name) {
            Some(v) => Ok(v),
            None => unsupported(i, &format!("no {name} field")),
        }
    }

    /// The access of one lane: element `c` at `addr + 4c` (a `u64`),
    /// valid where `valid` holds.
    fn access(
        &mut self,
        k: Kind,
        data: u32,
        lane: u32,
        addr: u32,
        valid: &dyn Fn(&mut Tx, u32) -> u32,
    ) {
        for c in 0..k.count {
            let a = self.opk64(op::I_ADD, addr, u64::from(4 * c));
            let ok = valid(self, c);
            if k.load {
                let v = self.mem_load(a, k.size, ok);
                let v = if k.signed {
                    let n = 32 - 8 * k.size;
                    let l = self.opk(op::SHIFT_LEFT_LOGICAL, v, n);
                    self.opk(op::SHIFT_RIGHT_ARITHMETIC, l, n)
                } else {
                    v
                };
                self.set_vreg(data + c, lane, v);
            } else {
                let v = self.vreg(data + c, lane);
                self.mem_store(a, k.size, v, ok);
            }
        }
    }

    pub(super) fn vmem(&mut self, i: &Inst) -> Res<()> {
        if i.encoding().name == "ENC_FLAT_GLBL" {
            self.global(i)
        } else {
            self.mubuf(i)
        }
    }

    fn global(&mut self, i: &Inst) -> Res<()> {
        let k = kind(i, "GLOBAL_")?;
        if self.mfield(i, "LDS")? != 0 {
            return unsupported(i, "LDS");
        }
        let off = self.mfield(i, "OFFSET")?;
        let off = ((off << 20) as i32 >> 20) as i64 as u64;
        let saddr = self.mfield(i, "SADDR")?;
        let vaddr = self.mfield(i, "ADDR")?;
        let data = if k.load {
            self.mfield(i, "VDST")?
        } else {
            self.mfield(i, "DATA")?
        };
        let base = if saddr == NULL || saddr == 0x7f {
            None
        } else if saddr < 106 && saddr % 2 == 0 {
            let lo = self.sreg(saddr);
            let hi = self.sreg(saddr + 1);
            Some(self.pair(lo, hi))
        } else {
            return unsupported(i, "SADDR");
        };
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let a = match base {
                None => {
                    let lo = t.vreg(vaddr, lane);
                    let hi = t.vreg(vaddr + 1, lane);
                    t.pair(lo, hi)
                }
                Some(b) => {
                    let o = t.vreg(vaddr, lane);
                    let o = t.zext(o);
                    t.op64(op::I_ADD, b, o)
                }
            };
            let a = t.opk64(op::I_ADD, a, off);
            let yes = t.m.c_bool(true);
            t.access(k, data, lane, a, &move |_, _| yes);
            Ok(())
        })
    }

    fn mubuf(&mut self, i: &Inst) -> Res<()> {
        let k = kind(i, "BUFFER_")?;
        for f in ["LDS", "TFE"] {
            if self.mfield(i, f)? != 0 {
                return unsupported(i, f);
            }
        }
        let inst_off = self.mfield(i, "OFFSET")?;
        let offen = self.mfield(i, "OFFEN")? != 0;
        let idxen = self.mfield(i, "IDXEN")? != 0;
        let vaddr = self.mfield(i, "VADDR")?;
        let data = self.mfield(i, "VDATA")?;
        let q = 4 * self.mfield(i, "SRSRC")?;
        let soff = self.mfield(i, "SOFFSET")?;
        let soff = self.scode32(i, soff)?;
        let w0 = self.sreg(q);
        let w1 = self.sreg(q + 1);
        let num = self.sreg(q + 2);
        let w3 = self.sreg(q + 3);
        let hi = self.opk(op::BITWISE_AND, w1, 0xffff);
        let base = self.pair(w0, hi);
        let stride = self.opk(op::SHIFT_RIGHT_LOGICAL, w1, 16);
        let stride = self.opk(op::BITWISE_AND, stride, 0x3fff);
        let swz = self.opk(op::SHIFT_RIGHT_LOGICAL, w1, 31);
        let swz = self.nz(swz);
        let tid = self.opk(op::BITWISE_AND, w3, 1 << 23);
        let tid = self.nz(tid);
        let oob = self.opk(op::SHIFT_RIGHT_LOGICAL, w3, 28);
        let oob = self.opk(op::BITWISE_AND, oob, 3);
        let not_raw = self.testk(op::I_NOT_EQUAL, oob, 3);
        let bad = self.or_b(swz, tid);
        let bad = self.or_b(bad, not_raw);
        let exec = self.sreg(EXEC_LO);
        let z = self.cu(0);
        let flag = self.cu(fault::RESOURCE);
        let any = self.nz(exec);
        let report = self.and_b(bad, any);
        let f = self.sel(report, flag, z);
        self.fault(f);
        let good = self.not_b(bad);
        self.lanes(exec, |t, lane| {
            let mut next = vaddr;
            let index = if idxen {
                let v = t.vreg(next, lane);
                next += 1;
                v
            } else {
                t.cu(0)
            };
            let voff = if offen { t.vreg(next, lane) } else { t.cu(0) };
            let off = t.opk(op::I_ADD, voff, inst_off);
            let off = t.zext(off);
            let idx = t.zext(index);
            let st = t.zext(stride);
            let rec = t.op64(op::I_MUL, idx, st);
            let rel = t.op64(op::I_ADD, rec, off);
            let so = t.zext(soff);
            let a = t.op64(op::I_ADD, base, so);
            let a = t.op64(op::I_ADD, a, rel);
            let limit = t.zext(num);
            let size = u64::from(k.size);
            let checked = t.op64(op::I_ADD, rel, so);
            let valid = move |t: &mut Tx, c: u32| {
                let end = t.opk64(op::I_ADD, checked, u64::from(4 * c) + size);
                let inside = t.test(op::U_LESS_THAN_EQUAL, end, limit);
                t.and_b(inside, good)
            };
            if k.load {
                for c in 0..k.count {
                    let zero = t.cu(0);
                    t.set_vreg(data + c, lane, zero);
                }
            }
            t.access(k, data, lane, a, &valid);
            Ok(())
        })
    }
}
