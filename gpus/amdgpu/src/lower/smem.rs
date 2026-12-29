//! Scalar memory (ISA chapter 7): S_LOAD_DWORD* from an SGPR-pair
//! address and S_BUFFER_LOAD_DWORD* through a V#. The byte offset is
//! added to the base and the two low address bits are dropped (§7.2.1).
//! In live PS5 views the unswizzled buffer span is NUM_RECORDS times
//! max(stride, 1), a compatibility inference from §8.1.8 Table 37.
//! Live views fault on an out-of-bounds dword; §7.5 does not specify
//! its returned value. The legacy path reads zero past NUM_RECORDS.
//! The cache invalidations do nothing.

use super::fault;
use super::tx::{NULL, Res, Tx, unsupported};
use crate::Inst;
use relift_gpu_nv::spirv::op;

const M0: u32 = 124;
const VCC_HI: u32 = 107;

pub(super) fn live_load(i: &Inst) -> bool {
    if i.field("OFFSET").is_none_or(|v| v >= 1 << 20) {
        return false;
    }
    let source = i.field("SOFFSET");
    if i.name().starts_with("S_LOAD_DWORD") {
        return source == Some(NULL);
    }
    i.name().starts_with("S_BUFFER_LOAD_DWORD")
        && i.field("SBASE").is_some_and(|s| s % 2 == 0)
        && matches!(source, Some(NULL | 0..=VCC_HI))
}

impl Tx {
    fn sfield(&self, i: &Inst, name: &str) -> Res<u32> {
        match i.field(name) {
            Some(v) => Ok(v),
            None => unsupported(i, &format!("no {name} field")),
        }
    }

    pub(super) fn smem(&mut self, i: &Inst) -> Res<()> {
        let name = i.name();
        if matches!(name, "S_DCACHE_INV" | "S_GL1_INV") {
            return Ok(());
        }
        let (buffer, ty) = if let Some(t) = name.strip_prefix("S_BUFFER_LOAD_") {
            (true, t)
        } else if let Some(t) = name.strip_prefix("S_LOAD_") {
            (false, t)
        } else {
            return unsupported(i, "scalar memory");
        };
        let count = match ty {
            "DWORD" => 1,
            "DWORDX2" => 2,
            "DWORDX4" => 4,
            "DWORDX8" => 8,
            "DWORDX16" => 16,
            _ => return unsupported(i, "scalar memory"),
        };
        let sdata = self.sfield(i, "SDATA")?;
        let align = count.min(4);
        if sdata % align != 0 || sdata + count > VCC_HI + 1 {
            return unsupported(i, "SDATA");
        }
        let base = 2 * self.sfield(i, "SBASE")?;
        if base + if buffer { 4 } else { 2 } > VCC_HI + 1 {
            return unsupported(i, "SBASE");
        }
        let off = self.sfield(i, "OFFSET")?;
        let inst_off = ((off << 11) as i32 >> 11) as i64;
        let soff = match self.sfield(i, "SOFFSET")? {
            NULL => None,
            c @ (0..=VCC_HI | M0) => Some(self.sreg(c)),
            c => return unsupported(i, &format!("SOFFSET {c}")),
        };
        let soff64 = match soff {
            Some(s) => self.zext(s),
            None => self.cu64(0),
        };
        let offset = self.opk64(op::I_ADD, soff64, inst_off as u64);
        let negative = if inst_off < 0 {
            self.testk64(op::S_LESS_THAN, offset, 0)
        } else {
            self.m.c_bool(false)
        };
        let k = self.cu(fault::OUTSIDE);
        let z = self.cu(0);
        let f = self.sel(negative, k, z);
        self.fault(f);
        let mut ok = self.not_b(negative);
        let lo = self.sreg(base);
        let hi = self.sreg(base + 1);
        let (addr, limit) = if buffer {
            let h = self.opk(op::BITWISE_AND, hi, 0xffff);
            let b = self.pair(lo, h);
            let stride = self.opk(op::SHIFT_RIGHT_LOGICAL, hi, 16);
            let (num, bad_stride) = if self.live_view && i.isa == crate::Isa::Ps5 {
                let stride = self.opk(op::BITWISE_AND, stride, 0x3fff);
                let strided = self.nz(stride);
                let one = self.cu(1);
                let stride = self.sel(strided, stride, one);
                let stride = self.zext(stride);
                let num = self.sreg(base + 2);
                let num = self.zext(num);
                let bytes = self.op64(op::I_MUL, num, stride);
                let swizzle = self.testk(op::U_GREATER_THAN_EQUAL, hi, 1 << 30);
                self.fault_if(swizzle, fault::RESOURCE);
                (bytes, swizzle)
            } else {
                let strided = if i.isa == crate::Isa::Ps5 {
                    self.testk(op::U_GREATER_THAN, stride, 1)
                } else {
                    let stride = self.opk(op::BITWISE_AND, stride, 0x3fff);
                    self.nz(stride)
                };
                let k = self.cu(fault::RESOURCE);
                let f = self.sel(strided, k, z);
                self.fault(f);
                let num = self.sreg(base + 2);
                let num = self.zext(num);
                (num, strided)
            };
            if self.live_view {
                let swizzle = self.testk(op::U_GREATER_THAN_EQUAL, hi, 1 << 30);
                self.fault_if(swizzle, fault::SWIZZLE);
                let low = self.opk(op::BITWISE_AND, lo, 3);
                let misaligned = self.nz(low);
                let aligned = self.opk64(op::BITWISE_AND, offset, !3);
                let end = self.opk64(op::I_ADD, aligned, u64::from(4 * count));
                let past = self.test(op::U_GREATER_THAN, end, num);
                let bad = self.or_b(misaligned, past);
                self.fault_if(bad, fault::RESOURCE);
                let valid = self.not_b(bad);
                ok = self.and_b(ok, valid);
            }
            let a = self.op64(op::I_ADD, b, offset);
            let good = self.not_b(bad_stride);
            (a, Some((num, offset, good)))
        } else {
            let b = self.pair(lo, hi);
            if self.live_view {
                ok = self.live_address(b, ok);
            }
            (self.op64(op::I_ADD, b, offset), None)
        };
        let addr = self.opk64(op::BITWISE_AND, addr, !3);
        let rel = limit.map(|(num, offset, good)| {
            let o = self.opk64(op::BITWISE_AND, offset, !3);
            (num, o, good)
        });
        let mut vals = Vec::new();
        for c in 0..count {
            let a = self.opk64(op::I_ADD, addr, u64::from(4 * c));
            let valid = match rel {
                Some((num, o, good)) => {
                    let end = self.opk64(op::I_ADD, o, u64::from(4 * c + 4));
                    let inside = self.test(op::U_LESS_THAN_EQUAL, end, num);
                    let v = self.and_b(inside, good);
                    self.and_b(v, ok)
                }
                None => ok,
            };
            vals.push(self.mem_load(a, 4, valid));
        }
        for (c, v) in vals.into_iter().enumerate() {
            self.set_sreg(sdata + c as u32, v);
        }
        Ok(())
    }
}
