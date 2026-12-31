//! Conditional Wave64 GLOBAL reads. AMD RDNA 2 §§9.1 (Table 51), 9.4,
//! 12.18.3. Require 64-bit global mode and independently authorized memory.
//! Section 9.6 gives zero and MEM_VIOL for bad-address reads; §3.10.1
//! Table 5 distinguishes translation errors. A grant miss proves neither.
//! Stop without reading or publishing rather than emulate a trap.

use super::fast_entry::Wave;
use super::fast_scalar::{WRAP, check, guard, reject};
use super::{EXEC_LO, Inst, LowerError, NULL, Res, Tx, op};
use crate::Isa;
use crate::lower::Register::{Scalar, Vector};
use crate::lower::RegisterAccess;

pub(in crate::lower) struct Load {
    scalar: Option<u32>,
    addr: u32,
    offset: i64,
    dst: u32,
    count: u32,
}

impl Load {
    pub(in crate::lower) fn parse(i: &Inst) -> Result<Self, &'static str> {
        if i.isa != Isa::Ps5 || i.encoding().name != "ENC_FLAT_GLBL" {
            return Err("FAST GLOBAL encoding");
        }
        let count = match i.name() {
            "GLOBAL_LOAD_DWORD" => 1,
            "GLOBAL_LOAD_DWORDX2" => 2,
            "GLOBAL_LOAD_DWORDX3" => 3,
            "GLOBAL_LOAD_DWORDX4" => 4,
            _ => return Err("FAST GLOBAL opcode"),
        };
        let [x, y] = [i.raw[0], i.raw[1]];
        if x & 0x0203_f000 != 0x8000 || y & 0x0080_ff00 != 0 {
            return Err("FAST GLOBAL controls");
        }
        let addr = y & 255;
        let scalar = match y >> 16 & 127 {
            NULL | 127 if addr == 255 => return Err("FAST GLOBAL address span"),
            NULL | 127 => None,
            s @ 0..=104 if s.is_multiple_of(2) => Some(s),
            _ => return Err("FAST GLOBAL scalar pair"),
        };
        let dst = y >> 24;
        if dst + count > 256 {
            return Err("FAST GLOBAL result span");
        }
        let offset = i64::from((x << 20) as i32 >> 20);
        Ok(Self {
            scalar,
            addr,
            offset,
            dst,
            count,
        })
    }

    pub(in crate::lower) fn record(&self, row: &mut RegisterAccess) {
        row.record(Scalar(EXEC_LO), false);
        row.record(Scalar(EXEC_LO + 1), false);
        row.record(Vector(self.addr), false);
        if let Some(s) = self.scalar {
            row.record(Scalar(s), false);
            row.record(Scalar(s + 1), false);
        } else {
            row.record(Vector(self.addr + 1), false);
        }
        for reg in self.dst..self.dst + self.count {
            row.record(Vector(reg), true);
        }
    }

    /// Reject non-48-bit roots before addition. The resulting wide sum
    /// cannot overflow, and a negative final address fails the span check.
    fn preflight(&self, t: &mut Tx, wave: Wave, lane: u32, base: Option<u32>) {
        let v = t.vreg(self.addr, lane);
        let (root, sum) = if let Some(root) = base {
            let delta = t.zext(v);
            (root, t.op64(op::I_ADD, root, delta))
        } else {
            let hi = t.vreg(self.addr + 1, lane);
            let root = t.pair(v, hi);
            (root, root)
        };
        let bad = t.testk64(op::U_GREATER_THAN_EQUAL, root, 1 << 48);
        reject(t, wave.fault, bad, WRAP);
        let address = t.opk64(op::I_ADD, sum, self.offset as u64);
        let bytes = t.cu64(u64::from(4 * self.count));
        let fetch = t.m.c_bool(true);
        let index = check(t, wave.fault, address, bytes, fetch);
        let slot = t.staged_lane(lane);
        t.st(slot, index);
    }
}

pub(super) fn emit(t: &mut Tx, wave: Wave, i: &Inst) -> Res<()> {
    let load = Load::parse(i).map_err(|e| LowerError::Unsupported(e.into()))?;
    let active = t.mask_union(EXEC_LO);
    let any = t.nz(active);
    let healthy = wave.ok(t);
    let run = t.and_b(any, healthy);
    t.when(run, |t| {
        let base = load.scalar.map(|s| {
            let lo = t.sreg(s);
            let hi = t.sreg(s + 1);
            t.pair(lo, hi)
        });
        let exec = t.sreg(EXEC_LO);
        t.lanes(exec, |t, lane| {
            load.preflight(t, wave, lane, base);
            Ok(())
        })?;
        guard(t, wave.fault, |t| {
            t.lanes(exec, |t, lane| {
                let slot = t.staged_lane(lane);
                let index = t.ld(slot);
                for c in 0..load.count {
                    let word = t.opk(op::I_ADD, index, c);
                    let ptr = t.window_ptr(word);
                    let value = t.m.emit(op::LOAD, t.u32t, &[ptr]);
                    t.set_vreg(load.dst + c, lane, value);
                }
                Ok(())
            })
        })
    })
}
