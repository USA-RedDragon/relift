use super::{
    fault,
    tx::{EXEC_LO, Res, Tx, unsupported},
};
use crate::Inst;
use relift_gpu_nv::spirv::op;
impl Tx {
    pub(super) fn ds(&mut self, i: &Inst) -> Res<()> {
        let f = |name| i.field(name).unwrap_or(0);
        if f("GDS") != 0 {
            return unsupported(i, "GDS");
        }
        if self.wave64
            && !matches!(
                i.name(),
                "DS_BPERMUTE_B32"
                    | "DS_MIN_F32"
                    | "DS_MAX_F32"
                    | "DS_MAX_U32"
                    | "DS_AND_B32"
                    | "DS_ADD_U32"
                    | "DS_ADD_RTN_U32"
            )
            && !i.name().starts_with("DS_READ")
            && !i.name().starts_with("DS_WRITE")
        {
            return unsupported(i, "wave64 compute");
        }
        if i.name() == "DS_BPERMUTE_B32" && self.waves.is_some() {
            let exec = self.sreg(EXEC_LO);
            let zero = self.cu(0);
            self.lanes(exec, |t, lane| {
                let addr = t.vreg(f("ADDR"), lane);
                let addr = t.opk(op::I_ADD, addr, f("OFFSET0"));
                let src = t.opk(op::SHIFT_RIGHT_LOGICAL, addr, 2);
                let src = t.opk(op::BITWISE_AND, src, 31);
                let src = if t.wave64 {
                    let half = t.opk(op::BITWISE_AND, lane, 32);
                    t.op(op::BITWISE_OR, half, src)
                } else {
                    src
                };
                let active = t.source_active(exec, src);
                let value = t.vreg(f("DATA0"), src);
                let value = t.sel(active, value, zero);
                let p = t.staged_lane(lane);
                t.st(p, value);
                Ok(())
            })?;
            return self.lanes(exec, |t, lane| {
                let p = t.staged_lane(lane);
                let value = t.ld(p);
                t.set_vreg(f("VDST"), lane, value);
                Ok(())
            });
        }
        let Some((var, words)) = self.lds else {
            return unsupported(i, "requires LDS allocation");
        };
        let float = i.isa == crate::Isa::Ps5
            && matches!(
                i.name(),
                "DS_MIN_F32" | "DS_MAX_F32" | "DS_MIN_RTN_F32" | "DS_MAX_RTN_F32"
            );
        let atomic = match i.name() {
            "DS_ADD_U32" | "DS_ADD_RTN_U32" => Some(op::ATOMIC_I_ADD),
            _ if i.isa != crate::Isa::Ps5 => None,
            "DS_MIN_I32" | "DS_MIN_RTN_I32" => Some(op::ATOMIC_S_MIN),
            "DS_MAX_I32" | "DS_MAX_RTN_I32" => Some(op::ATOMIC_S_MAX),
            "DS_MIN_U32" | "DS_MIN_RTN_U32" => Some(op::ATOMIC_U_MIN),
            "DS_MAX_U32" | "DS_MAX_RTN_U32" => Some(op::ATOMIC_U_MAX),
            "DS_AND_B32" | "DS_AND_RTN_B32" => Some(op::ATOMIC_AND),
            "DS_OR_B32" | "DS_OR_RTN_B32" => Some(op::ATOMIC_OR),
            _ => None,
        };
        let addtid = i.isa == crate::Isa::Ps5
            && matches!(i.name(), "DS_READ_ADDTID_B32" | "DS_WRITE_ADDTID_B32");
        let st64 = i.isa == crate::Isa::Ps5
            && matches!(i.name(), "DS_READ2ST64_B32" | "DS_WRITE2ST64_B32");
        let st64_wide = self.wave64 && matches!(i.name(), "DS_READ2ST64_B64" | "DS_WRITE2ST64_B64");
        let (width, pair) = match i.name() {
            _ if st64_wide && f("OFFSET0") != f("OFFSET1") => (2, true),
            _ if st64 && f("OFFSET0") != f("OFFSET1") => (1, true),
            "DS_READ_B32" | "DS_WRITE_B32" => (1, false),
            _ if addtid || float || atomic.is_some() => (1, false),
            "DS_READ_B64" | "DS_WRITE_B64" => (2, false),
            "DS_READ_B96" | "DS_WRITE_B96" if i.isa == crate::Isa::Ps5 => (3, false),
            "DS_READ_B128" | "DS_WRITE_B128" => (4, false),
            "DS_READ2_B32" | "DS_WRITE2_B32" if !self.wave64 || f("OFFSET0") != f("OFFSET1") => {
                (1, true)
            }
            "DS_READ2_B64" | "DS_WRITE2_B64" if f("OFFSET0") != f("OFFSET1") => (2, true),
            _ => return unsupported(i, "LDS operation"),
        };
        let read = i.name().starts_with("DS_READ");
        let count = if pair { 2 } else { 1 };
        if (read && f("VDST") + count * width > 256)
            || (!read && (f("DATA0") + width > 256 || (pair && f("DATA1") + width > 256)))
        {
            return unsupported(i, "VGPR range");
        }
        let store = !read && !float && atomic.is_none();
        if self.live_view {
            if self.waves != Some(1) {
                return unsupported(i, "checked LDS requires one serialized wave");
            }
            self.begin_lds(words, store);
        }
        let ptr = self.m.t_ptr(4, self.u32t);
        let exec = self.sreg(EXEC_LO);
        self.lanes(exec, |t, lane| {
            let base = if addtid {
                let m0 = t.sreg(124);
                let low = t.opk(op::BITWISE_AND, m0, 0xffff);
                let bytes = t.opk(op::SHIFT_LEFT_LOGICAL, lane, 2);
                t.op(op::I_ADD, low, bytes)
            } else {
                t.vreg(f("ADDR"), lane)
            };
            for j in 0..count {
                let offset = if pair {
                    let stride = if st64 || st64_wide {
                        256 * width
                    } else {
                        4 * width
                    };
                    stride * if j == 0 { f("OFFSET0") } else { f("OFFSET1") }
                } else {
                    i.raw[0] & 65535
                };
                let address = t.opk(op::I_ADD, base, offset);
                let align_mask = if pair { 4 * width - 1 } else { 3 };
                let check = if addtid {
                    t.op(op::BITWISE_OR, address, base)
                } else {
                    address
                };
                let bits = t.opk(op::BITWISE_AND, check, align_mask);
                let aligned = t.testk(op::I_EQUAL, bits, 0);
                let limit = (4 * (words - width) + 1).saturating_sub(offset);
                let inside = t.testk(op::U_LESS_THAN, base, limit);
                let ok = t.and_b(aligned, inside);
                let mis = t.selk(aligned, 0, fault::MISALIGNED);
                let out = if t.live_view {
                    t.selk(inside, 0, fault::LDS_BOUNDS)
                } else if t.wave64 {
                    if read {
                        let zero = t.cu(0);
                        for k in 0..width {
                            t.set_vreg(f("VDST") + width * j + k, lane, zero);
                        }
                    }
                    if i.name() == "DS_ADD_RTN_U32" {
                        let outside = t.not_b(inside);
                        t.when(outside, |t| {
                            let zero = t.cu(0);
                            t.set_vreg(f("VDST"), lane, zero);
                            Ok(())
                        })?;
                    }
                    let end = (4 * words.next_multiple_of(256)).saturating_sub(offset);
                    let possible = t.testk(op::U_LESS_THAN, base, end);
                    let reason = t.selk(inside, 0, fault::LDS_PADDING);
                    let zero = t.cu(0);
                    t.sel(possible, reason, zero)
                } else {
                    t.selk(inside, 0, fault::OUTSIDE)
                };
                let bits = t.op(op::BITWISE_OR, mis, out);
                t.fault(bits);
                t.when(ok, |t| {
                    let first = t.opk(op::SHIFT_RIGHT_LOGICAL, address, 2);
                    for k in 0..width {
                        let index = t.opk(op::I_ADD, first, k);
                        let access = |t: &mut Tx| {
                            let p = t.m.emit(op::ACCESS_CHAIN, ptr, &[var, index]);
                            if read {
                                let v = t.ld(p);
                                t.set_vreg(f("VDST") + width * j + k, lane, v);
                            } else {
                                let v =
                                    t.vreg(if j == 0 { f("DATA0") } else { f("DATA1") } + k, lane);
                                if float {
                                    let old = t.atomic_float(
                                        p,
                                        v,
                                        i.name().starts_with("DS_MAX"),
                                        super::atomic::Target::Lds,
                                    );
                                    if i.name().contains("_RTN_") {
                                        t.set_vreg(f("VDST"), lane, old);
                                    }
                                } else if let Some(opcode) = atomic {
                                    let workgroup = t.cu(2);
                                    let relaxed = t.cu(0);
                                    let old = t.m.emit(opcode, t.u32t, &[p, workgroup, relaxed, v]);
                                    if i.name().contains("_RTN_") {
                                        t.set_vreg(f("VDST"), lane, old);
                                    }
                                } else {
                                    t.st(p, v);
                                }
                            }
                            Ok(())
                        };
                        if t.live_view {
                            let ready = t.check_lds(index, store);
                            t.when(ready, access)?;
                        } else {
                            access(t)?;
                        }
                    }
                    Ok(())
                })?;
            }
            Ok(())
        })
    }
}
