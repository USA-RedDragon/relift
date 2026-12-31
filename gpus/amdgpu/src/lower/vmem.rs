//! Vector memory instructions: GLOBAL loads and stores (ISA §9.4) and
//! MUBUF dword, byte and short loads and stores on raw buffers (§8.1.5):
//! OOB_SELECT 3, where the SGPR offset counts against NUM_RECORDS.
//! Addresses are byte addresses of the known-answer memory window.

use super::fault;
use super::format::BufferElement;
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

/// (Directory kind, maximum fixed field end). Zero end denotes a descriptor-defined span.
pub fn pixel_buffer_layout(i: &Inst) -> (u32, u32) {
    if i.encoding().name == "ENC_MTBUF" {
        return (3, crate::cfg::ngg::typed_end(i).map_or(0, u32::from));
    }
    if i.name().starts_with("BUFFER_LOAD_FORMAT_") {
        return (2, 0);
    }
    (0, pixel_record_end(i).unwrap_or(0))
}

/// Fixed indexed access whose entire byte extent can be proved inside one record.
fn pixel_record_end(i: &Inst) -> Option<u32> {
    let (size, words) = raw_load(i).ok()?;
    let offset = i.field("OFFSET")?;
    (size == 4
        && offset.is_multiple_of(4)
        && i.field("IDXEN")? == 1
        && i.field("OFFEN")? == 0
        && i.field("SOFFSET")? == 128)
        .then_some(offset + words * size)
}

pub(super) fn raw_load(i: &Inst) -> Res<(u32, u32)> {
    let k = kind(i, "BUFFER_")?;
    if !k.load {
        return unsupported(i, "pixel buffer store effect");
    }
    Ok((k.size, k.count))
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

/// RDNA 2 §9.4. GLOBAL atomics use DATA for the operand (followed
/// by the comparison for CMPSWAP), and a distinct VDST for GLC.
fn global_atomic(i: &Inst) -> Option<u16> {
    if i.isa != crate::Isa::Ps5 {
        return None;
    }
    Some(match i.name() {
        "GLOBAL_ATOMIC_SWAP" => op::ATOMIC_EXCHANGE,
        "GLOBAL_ATOMIC_CMPSWAP" => op::ATOMIC_COMPARE_EXCHANGE,
        "GLOBAL_ATOMIC_ADD" | "GLOBAL_ATOMIC_SUB" => op::ATOMIC_I_ADD,
        "GLOBAL_ATOMIC_SMIN" => op::ATOMIC_S_MIN,
        "GLOBAL_ATOMIC_UMIN" => op::ATOMIC_U_MIN,
        "GLOBAL_ATOMIC_SMAX" => op::ATOMIC_S_MAX,
        "GLOBAL_ATOMIC_UMAX" => op::ATOMIC_U_MAX,
        "GLOBAL_ATOMIC_AND" => op::ATOMIC_AND,
        "GLOBAL_ATOMIC_OR" => op::ATOMIC_OR,
        "GLOBAL_ATOMIC_XOR" => op::ATOMIC_XOR,
        _ => return None,
    })
}

fn global_atomic_x2(i: &Inst) -> Option<super::atomic::Qword> {
    use super::atomic::Qword;
    if i.isa != crate::Isa::Ps5 {
        return None;
    }
    Some(match i.name() {
        "GLOBAL_ATOMIC_SWAP_X2" => Qword::Direct(op::ATOMIC_EXCHANGE),
        "GLOBAL_ATOMIC_CMPSWAP_X2" => Qword::Compare,
        "GLOBAL_ATOMIC_ADD_X2" => Qword::Direct(op::ATOMIC_I_ADD),
        "GLOBAL_ATOMIC_SUB_X2" => Qword::Sub,
        "GLOBAL_ATOMIC_SMIN_X2" => Qword::Direct(op::ATOMIC_S_MIN),
        "GLOBAL_ATOMIC_UMIN_X2" => Qword::Direct(op::ATOMIC_U_MIN),
        "GLOBAL_ATOMIC_SMAX_X2" => Qword::Direct(op::ATOMIC_S_MAX),
        "GLOBAL_ATOMIC_UMAX_X2" => Qword::Direct(op::ATOMIC_U_MAX),
        "GLOBAL_ATOMIC_AND_X2" => Qword::Direct(op::ATOMIC_AND),
        "GLOBAL_ATOMIC_OR_X2" => Qword::Direct(op::ATOMIC_OR),
        "GLOBAL_ATOMIC_XOR_X2" => Qword::Direct(op::ATOMIC_XOR),
        "GLOBAL_ATOMIC_INC_X2" => Qword::Inc,
        "GLOBAL_ATOMIC_DEC_X2" => Qword::Dec,
        "GLOBAL_ATOMIC_FCMPSWAP_X2" => Qword::FloatCompare,
        "GLOBAL_ATOMIC_FMIN_X2" => Qword::FloatExtreme(false),
        "GLOBAL_ATOMIC_FMAX_X2" => Qword::FloatExtreme(true),
        _ => return None,
    })
}

pub fn ps5_global_integer_qword(i: &Inst) -> bool {
    use super::atomic::Qword;
    global_atomic_x2(i)
        .is_some_and(|op| !matches!(op, Qword::FloatCompare | Qword::FloatExtreme(_)))
}

/// RDNA §5.2 and §9.1: aligned SGPR pairs, including VCC and EXEC.
/// TTMP pairs belong to privileged trap handlers, not user shaders.
fn global_pair(saddr: u32) -> bool {
    (saddr <= super::tx::VCC_LO || saddr == EXEC_LO) && saddr.is_multiple_of(2)
}

pub(super) fn live_global(i: &Inst, guarded: bool) -> bool {
    if guarded && ps5_global_integer_qword(i) {
        return true;
    }
    if let Some(opcode) = global_atomic(i) {
        let address = match i.field("SADDR") {
            Some(NULL | 0x7f) => i.field("ADDR").is_some_and(|v| v < 255),
            Some(s) => global_pair(s),
            None => false,
        };
        return address
            && i.field("LDS") == Some(0)
            && (opcode != op::ATOMIC_COMPARE_EXCHANGE || i.field("DATA").is_some_and(|v| v < 255));
    }
    let Ok(k) = kind(i, "GLOBAL_") else {
        return false;
    };
    k.size == 4
        && (k.load || k.count == 1)
        && (!k.load || i.field("VDST").is_some_and(|v| v <= 256 - k.count))
        && !(matches!(i.field("SADDR"), Some(NULL | 0x7f)) && i.field("ADDR") == Some(255))
}

pub(super) fn live_formatted_store(i: &Inst) -> bool {
    i.name() == "BUFFER_STORE_FORMAT_XYZW"
        && i.field("IDXEN") == Some(1)
        && i.field("VDATA").is_some_and(|r| r <= 252)
        && i.field("SOFFSET") == Some(128)
        && ["OFFSET", "OFFEN", "GLC", "SLC", "DLC", "LDS", "TFE"]
            .into_iter()
            .all(|f| i.field(f) == Some(0))
}

pub(super) fn live_buffer(i: &Inst, mode: u8) -> bool {
    if matches!(i.name(), "BUFFER_ATOMIC_OR_X2" | "BUFFER_ATOMIC_SWAP_X2") {
        return i.field("VDATA").is_some_and(|v| v < 255);
    }
    if matches!(i.name(), "BUFFER_ATOMIC_FMIN" | "BUFFER_ATOMIC_FMAX") {
        return matches!(mode, 0xc0 | 0xd0 | 0xe0 | 0xf0);
    }
    if i.name() == "BUFFER_LOAD_FORMAT_XYZ" {
        return i.field("VDATA").is_some_and(|v| v <= 253);
    }
    if matches!(
        i.name(),
        "BUFFER_ATOMIC_ADD" | "BUFFER_ATOMIC_SUB" | "BUFFER_ATOMIC_AND" | "BUFFER_ATOMIC_OR"
    ) {
        return true;
    }
    let Ok(k) = kind(i, "BUFFER_") else {
        return false;
    };
    (k.size == 4 || (k.load && !k.signed)) && i.field("VDATA").is_some_and(|v| v <= 256 - k.count)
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

    pub(super) fn global_snapshot(&mut self, i: &Inst) -> Res<()> {
        let source = self.mfield(i, "ADDR")?;
        let dst = self.mfield(i, "VDST")?;
        let lane = self.cu(0);
        let offset = self.vreg(source, lane);
        let base = self.load_word(24);
        let size = self.load_word(25);
        let enough = self.testk(op::U_GREATER_THAN_EQUAL, size, 16);
        let rest = self.opk(op::I_SUB, size, 16);
        let fits = self.test(op::U_LESS_THAN_EQUAL, offset, rest);
        let a = self.op(op::I_ADD, base, offset);
        let no_wrap = self.test(op::U_GREATER_THAN_EQUAL, a, base);
        let align = self.opk(op::BITWISE_AND, a, 3);
        let align = self.testk(op::I_EQUAL, align, 0);
        let word = self.opk(op::SHIFT_RIGHT_LOGICAL, a, 2);
        let length = self.window_words();
        let room = self.testk(op::U_GREATER_THAN_EQUAL, length, 4);
        let last = self.opk(op::I_SUB, length, 4);
        let in_buffer = self.test(op::U_LESS_THAN_EQUAL, word, last);
        let valid = [fits, no_wrap, align, room, in_buffer]
            .into_iter()
            .fold(enough, |valid, condition| self.and_b(valid, condition));
        let bits = self.selk(valid, 0, 0x0800_0000);
        self.fault(bits);
        for c in 0..4 {
            let at = self.opk(op::I_ADD, word, c);
            let value = self.window_load(at, valid);
            self.set_vreg(dst + c, lane, value);
        }
        Ok(())
    }

    fn global(&mut self, i: &Inst) -> Res<()> {
        let wide = global_atomic_x2(i);
        if matches!(
            wide,
            Some(super::atomic::Qword::FloatCompare | super::atomic::Qword::FloatExtreme(_))
        ) && i.field("DLC") == Some(1)
        {
            return unsupported(i, "unverified floating GLOBAL x2 DLC");
        }
        if wide.is_some() {
            if self.waves.is_none()
                || (self.live_view && !(self.guarded && ps5_global_integer_qword(i)))
            {
                return unsupported(i, "requires a qword-aligned atomic compute window");
            }
            if self.live_view && (i.field("SADDR") != Some(0) || i.field("OFFSET") != Some(0)) {
                return unsupported(
                    i,
                    "guarded qword atomic requires direct s[0:1] at offset zero",
                );
            }
        }
        let atomic = global_atomic(i);
        let k = if atomic.is_some() || wide.is_some() {
            Kind {
                load: false,
                size: if wide.is_some() { 8 } else { 4 },
                count: 1,
                signed: false,
            }
        } else {
            kind(i, "GLOBAL_")?
        };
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
        if atomic == Some(op::ATOMIC_COMPARE_EXCHANGE) && data == 255 {
            return unsupported(i, "comparison crosses VGPR range");
        }
        let base = if saddr == NULL || saddr == 0x7f {
            if vaddr == 255 {
                return unsupported(i, "address crosses VGPR range");
            }
            None
        } else if global_pair(saddr) {
            let lo = self.sreg(saddr);
            let hi = self.sreg(saddr + 1);
            Some(self.pair(lo, hi))
        } else {
            return unsupported(i, "SADDR");
        };
        let dst = if atomic.is_some() || wide.is_some() {
            self.mfield(i, "VDST")?
        } else {
            0
        };
        let glc = i.field("GLC") == Some(1);
        if let Some(op) = wide {
            let count = if op.takes_compare() { 4 } else { 2 };
            if data > 256 - count || (glc && dst == 255) {
                return unsupported(i, "atomic pair crosses VGPR range");
            }
        }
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
            let root = base.unwrap_or(a);
            let a = t.opk64(op::I_ADD, a, off);
            let yes = t.m.c_bool(true);
            let valid = if t.live_view {
                t.live_address(root, yes)
            } else {
                yes
            };
            if let Some(op) = wide {
                let (ok, word) = t.checked(a, 8, valid);
                let ok = t.writable(word, ok);
                let low = t.vreg(data, lane);
                let high = t.vreg(data + 1, lane);
                let value = t.pair(low, high);
                let cmp = op.takes_compare().then(|| {
                    let low = t.vreg(data + 2, lane);
                    let high = t.vreg(data + 3, lane);
                    t.pair(low, high)
                });
                let zero = t.cu(0);
                if glc {
                    t.set_vreg(dst, lane, zero);
                    t.set_vreg(dst + 1, lane, zero);
                }
                return t.when(ok, |t| {
                    let ptr = t.qword_ptr(word);
                    let old = t.qword_atomic(ptr, op, value, cmp);
                    if glc {
                        let low = t.lo(old);
                        let high = t.hi(old);
                        t.set_vreg(dst, lane, low);
                        t.set_vreg(dst + 1, lane, high);
                    }
                    Ok(())
                });
            }
            if let Some(opcode) = atomic {
                let (ok, word) = t.checked(a, 4, valid);
                let ok = t.writable(word, ok);
                let zero = t.cu(0);
                let value = t.vreg(data, lane);
                let cmp = (opcode == op::ATOMIC_COMPARE_EXCHANGE).then(|| t.vreg(data + 1, lane));
                if glc {
                    t.set_vreg(dst, lane, zero);
                }
                return t.when(ok, |t| {
                    let p = t.window_ptr(word);
                    let old = if let Some(cmp) = cmp {
                        let scope = t.cu(1);
                        t.m.emit(opcode, t.u32t, &[p, scope, zero, zero, value, cmp])
                    } else {
                        let x = if i.name() == "GLOBAL_ATOMIC_SUB" {
                            t.op(op::I_SUB, zero, value)
                        } else {
                            value
                        };
                        t.atomic(opcode, p, x)
                    };
                    if glc {
                        t.set_vreg(dst, lane, old);
                    }
                    Ok(())
                });
            }
            if t.live_view && k.load && k.count > 1 {
                let align = t.cu(4);
                let bytes = t.cu64(u64::from(k.count) * 4);
                let (ok, first) = t.checked_range(a, align, bytes, valid);
                for c in 0..k.count {
                    let word = t.opk(op::I_ADD, first, c);
                    let value = t.window_load(word, ok);
                    t.set_vreg(data + c, lane, value);
                }
            } else {
                t.access(k, data, lane, a, &move |_, _| valid);
            }
            Ok(())
        })
    }

    /// A MUBUF instruction's buffer resource and address fields.
    pub(super) fn buffer(&mut self, i: &Inst) -> Res<Buf> {
        for f in ["LDS", "TFE"] {
            if f == "LDS" && i.encoding().name == "ENC_MTBUF" {
                continue;
            }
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
        let bad = self.or_b(swz, tid);
        let exec = self.sreg(EXEC_LO);
        let mut b = Buf {
            base,
            stride,
            num,
            w3,
            oob,
            bad,
            soff,
            inst_off,
            offen,
            idxen,
            vaddr,
            data,
            exec,
        };
        if self.live_view {
            let flags = self.opk(op::BITWISE_AND, w1, 0xc000_0000);
            let swizzle = self.nz(flags);
            let bits = self.opk(op::BITWISE_AND, w3, 0x0e18_0000);
            let reserved = self.nz(bits);
            self.resource_fault(&b, swizzle, fault::SWIZZLE);
            self.resource_fault(&b, tid, fault::ADD_TID);
            self.resource_fault(&b, reserved, fault::RESERVED);
            let word = self.opk(op::BITWISE_AND, w3, !0x3000_0000);
            let form = if matches!(
                i.name(),
                "BUFFER_LOAD_DWORD"
                    | "BUFFER_LOAD_DWORDX2"
                    | "BUFFER_LOAD_DWORDX3"
                    | "BUFFER_LOAD_DWORDX4"
                    | "BUFFER_STORE_DWORD"
                    | "BUFFER_STORE_DWORDX2"
                    | "BUFFER_STORE_DWORDX3"
                    | "BUFFER_STORE_DWORDX4"
            ) {
                let format = self.opk(op::BITWISE_AND, w3, 0x0007_f000);
                let invalid = self.testk(op::I_EQUAL, format, 0);
                let ty = self.opk(op::BITWISE_AND, w3, 0xc000_0000);
                let not_buffer = self.nz(ty);
                self.resource_fault(&b, invalid, fault::BUFFER_FORMAT);
                self.resource_fault(&b, not_buffer, fault::BUFFER_TYPE);
                let control = self.opk(op::BITWISE_AND, w3, 0x0e78_0000);
                let control = self.nz(control);
                let bad = self.or_b(control, invalid);
                self.or_b(bad, not_buffer)
            } else if i.name() == "BUFFER_LOAD_FORMAT_XYZ" {
                let uint = self.testk(op::I_NOT_EQUAL, word, 0x0104_8fac);
                let sint = self.testk(op::I_NOT_EQUAL, word, 0x0104_9fac);
                let float = self.testk(op::I_NOT_EQUAL, word, 0x0104_afac);
                let neither = self.and_b(uint, sint);
                self.and_b(neither, float)
            } else {
                let scalar = self.testk(op::I_NOT_EQUAL, word, 0x0101_4004);
                let identity = self.testk(op::I_NOT_EQUAL, word, 0x0101_4fac);
                self.and_b(scalar, identity)
            };
            let raw = self.testk(op::I_EQUAL, oob, 3);
            let strided = self.nz(stride);
            let ambiguous = self.and_b(raw, strided);
            let reject = self.or_b(swizzle, form);
            let reject = self.or_b(reject, ambiguous);
            b.bad = self.or_b(bad, reject);
        }
        Ok(b)
    }

    /// Reports `bad` resources of a wave with lanes running.
    fn resource_fault(&mut self, b: &Buf, bad: u32, bits: u32) {
        let active = if self.wave64 {
            self.mask_union(EXEC_LO)
        } else {
            b.exec
        };
        let any = self.nz(active);
        let report = self.and_b(bad, any);
        self.fault_if(report, bits);
    }

    /// The `u64` index and offset of `lane`'s access (§8.1.5).
    fn buffer_lane(&mut self, b: &Buf, lane: u32) -> (u32, u32) {
        self.buffer_address(b, lane, self.live_view)
    }

    fn buffer_address(&mut self, b: &Buf, lane: u32, wide: bool) -> (u32, u32) {
        let mut next = b.vaddr;
        let index = if b.idxen {
            let v = self.vreg(next, lane);
            next += 1;
            v
        } else {
            self.cu(0)
        };
        let voff = if b.offen {
            self.vreg(next, lane)
        } else {
            self.cu(0)
        };
        if wide {
            let v = self.zext(voff);
            let off = self.opk64(op::I_ADD, v, u64::from(b.inst_off));
            return (self.zext(index), off);
        }
        let off = self.opk(op::I_ADD, voff, b.inst_off);
        (self.zext(index), self.zext(off))
    }

    /// RDNA 2 ISA §8.1.5, Tables 31–35: one indexed, unmodified structured
    /// record. OOB_SELECT 0 drops the entire store when its index is outside
    /// NumRecords or its byte offset is outside stride. At offset zero we
    /// require the whole element to fit in one stride. RESOURCE_LEVEL clear
    /// is accepted by compatibility inference, not a native-hardware claim.
    fn mubuf_format_store(&mut self, i: &Inst) -> Res<()> {
        if !self.guarded || !live_formatted_store(i) {
            return unsupported(i, "guarded indexed format store controls");
        }
        let b = self.buffer(i)?;
        let high = self.sreg(4 * self.mfield(i, "SRSRC")? + 1);
        let flags = self.opk(op::BITWISE_AND, high, 0xc000_0000);
        let unscrambled = self.testk(op::I_EQUAL, flags, 0);
        let control = self.opk(op::BITWISE_AND, b.w3, !0x0107_f000);
        let identity = self.testk(op::I_EQUAL, control, 0xfac);
        let stride = self.testk(op::U_GREATER_THAN_EQUAL, b.stride, 16);
        let low = self.opk(op::BITWISE_AND, b.stride, 3);
        let aligned = self.testk(op::I_EQUAL, low, 0);
        let fmt = self.opk(op::SHIFT_RIGHT_LOGICAL, b.w3, 12);
        let fmt = self.opk(op::BITWISE_AND, fmt, 127);
        let f = self.format(fmt);
        let four = self.testk(op::I_EQUAL, f.comps, 4);
        let full = self.testk(op::I_EQUAL, f.bits, 32);
        let valid = self.and_b(four, full);
        let good = self.and_b(unscrambled, identity);
        let good = self.and_b(good, stride);
        let good = self.and_b(good, aligned);
        let good = self.and_b(good, valid);
        let bad = self.not_b(good);
        self.resource_fault(&b, bad, fault::RESOURCE);
        self.lanes(b.exec, |t, lane| {
            let (idx, _) = t.buffer_lane(&b, lane);
            let num = t.zext(b.num);
            let inside = t.test(op::U_LESS_THAN, idx, num);
            let valid = t.and_b(inside, good);
            let stride = t.zext(b.stride);
            let rel = t.op64(op::I_MUL, idx, stride);
            let addr = t.op64(op::I_ADD, b.base, rel);
            let align = t.cu(4);
            let size = t.cu64(16);
            let (ok, first) = t.checked_range(addr, align, size, valid);
            for c in 0..4 {
                let word = t.opk(op::I_ADD, first, c);
                let value = t.vreg(b.data + c, lane);
                t.window_store(word, value, None, ok);
            }
            Ok(())
        })
    }

    fn window_buffer(&mut self, i: &Inst, directory: Option<[u32; 4]>) -> Res<Buf> {
        let mut b = self.buffer(i)?;
        if let Some([base, _, stride, records]) = directory {
            b.base = self.zext(base);
            b.base = self.opk64(op::SHIFT_LEFT_LOGICAL, b.base, 2);
            b.num = records;
            b.stride = stride;
        }
        Ok(b)
    }

    fn mubuf(&mut self, i: &Inst) -> Res<()> {
        self.buffer_access(i, None)
    }

    pub(super) fn buffer_access(&mut self, i: &Inst, directory: Option<[u32; 4]>) -> Res<()> {
        if i.name() == "BUFFER_STORE_FORMAT_XYZW" && self.live_view {
            return self.mubuf_format_store(i);
        }
        if directory.is_some() && i.encoding().name == "ENC_MTBUF" {
            return self.formatted_access(i, u32::from(i.op().opcode) + 1, directory);
        }
        if let Some(n) = i.name().strip_prefix("BUFFER_LOAD_FORMAT_") {
            return self.formatted_access(i, n.len() as u32, directory);
        }
        let wide = matches!(
            i.name(),
            "BUFFER_ATOMIC_OR_X2" | "BUFFER_ATOMIC_AND_X2" | "BUFFER_ATOMIC_SWAP_X2"
        );
        if wide && (i.isa != crate::Isa::Ps5 || self.waves.is_none()) {
            return unsupported(i, "PS5 compute wave required");
        }
        let atomic = match i.name() {
            "BUFFER_ATOMIC_SWAP" | "BUFFER_ATOMIC_SWAP_X2" => Some(op::ATOMIC_EXCHANGE),
            "BUFFER_ATOMIC_CMPSWAP" => Some(op::ATOMIC_COMPARE_EXCHANGE),
            "BUFFER_ATOMIC_ADD" | "BUFFER_ATOMIC_SUB" => Some(op::ATOMIC_I_ADD),
            "BUFFER_ATOMIC_SMIN" => Some(op::ATOMIC_S_MIN),
            "BUFFER_ATOMIC_UMIN" => Some(op::ATOMIC_U_MIN),
            "BUFFER_ATOMIC_SMAX" => Some(op::ATOMIC_S_MAX),
            "BUFFER_ATOMIC_UMAX" => Some(op::ATOMIC_U_MAX),
            "BUFFER_ATOMIC_AND" | "BUFFER_ATOMIC_AND_X2" => Some(op::ATOMIC_AND),
            "BUFFER_ATOMIC_OR" | "BUFFER_ATOMIC_OR_X2" => Some(op::ATOMIC_OR),
            "BUFFER_ATOMIC_XOR" => Some(op::ATOMIC_XOR),
            _ => None,
        };
        let float = matches!(i.name(), "BUFFER_ATOMIC_FMIN" | "BUFFER_ATOMIC_FMAX")
            && i.isa == crate::Isa::Ps5
            && (self.kat || self.waves.is_some());
        let k = if atomic.is_some() || float {
            Kind {
                load: false,
                size: if wide { 8 } else { 4 },
                count: 1,
                signed: false,
            }
        } else {
            kind(i, "BUFFER_")?
        };
        let b = self.window_buffer(i, directory)?;
        let bad = if self.live_view || self.wide_snapshot.is_some() || directory.is_some() {
            b.bad
        } else {
            let not_raw = self.testk(op::I_NOT_EQUAL, b.oob, 3);
            self.or_b(b.bad, not_raw)
        };
        self.resource_fault(&b, bad, fault::RESOURCE);
        let good = self.not_b(bad);
        let data = b.data;
        if (wide || atomic == Some(op::ATOMIC_COMPARE_EXCHANGE)) && data == 255 {
            return unsupported(i, "atomic pair crosses VGPR range");
        }
        self.lanes(b.exec, |t, lane| {
            let (idx, off) = t.buffer_address(&b, lane, t.live_view || directory.is_some());
            let st = t.zext(b.stride);
            let rec = t.op64(op::I_MUL, idx, st);
            let rel = t.op64(op::I_ADD, rec, off);
            let so = t.zext(b.soff);
            let a = t.op64(op::I_ADD, b.base, so);
            let a = t.op64(op::I_ADD, a, rel);
            let limit = t.zext(b.num);
            let size = u64::from(k.size);
            let checked = t.op64(op::I_ADD, rel, so);
            let valid = move |t: &mut Tx, c: u32| {
                let end = t.opk64(op::I_ADD, checked, u64::from(4 * c) + size);
                let inside = t.test(op::U_LESS_THAN_EQUAL, end, limit);
                if t.wide_snapshot.is_some() || directory.is_some() {
                    let in_index = t.test(op::U_LESS_THAN, idx, limit);
                    let raw = t.testk(op::I_EQUAL, b.oob, 3);
                    let valid = t.sel_b(raw, inside, in_index);
                    return t.and_b(valid, good);
                }
                if t.live_view {
                    let at = t.opk64(op::I_ADD, off, u64::from(4 * c));
                    let in_stride = t.test(op::U_LESS_THAN, at, st);
                    let in_index = t.test(op::U_LESS_THAN, idx, limit);
                    let structured = t.and_b(in_index, in_stride);
                    let index_only = t.testk(op::I_EQUAL, b.oob, 1);
                    let first = t.sel_b(index_only, in_index, structured);
                    let nonempty = t.nz(b.num);
                    let raw = t.testk(op::I_EQUAL, b.oob, 3);
                    let last = t.sel_b(raw, inside, nonempty);
                    let indexed = t.testk(op::U_LESS_THAN, b.oob, 2);
                    let valid = t.sel_b(indexed, first, last);
                    return t.and_b(valid, good);
                }
                t.and_b(inside, good)
            };
            if atomic.is_some() || float {
                let in_range = valid(t, 0);
                let (ok, word) = t.checked(a, k.size, in_range);
                let ok = t.writable(word, ok);
                let x = t.vreg(data, lane);
                let zero = t.cu(0);
                let x = if i.name() == "BUFFER_ATOMIC_SUB" {
                    t.op(op::I_SUB, zero, x)
                } else {
                    x
                };
                let glc = i.field("GLC") == Some(1);
                if glc {
                    t.set_vreg(data, lane, zero);
                }
                if let Some(opcode) = atomic.filter(|_| wide) {
                    let hi = t.vreg(data + 1, lane);
                    if t.live_view {
                        if t.waves != Some(1) {
                            return unsupported(i, "private X2 requires one serialized wave");
                        }
                        if glc {
                            t.set_vreg(data + 1, lane, zero);
                        }
                        return t.when(ok, |t| {
                            let next = t.opk(op::I_ADD, word, 1);
                            for (at, value, dst) in [(word, x, data), (next, hi, data + 1)] {
                                let p = t.window_ptr(at);
                                let old = t.atomic(opcode, p, value);
                                if glc {
                                    t.set_vreg(dst, lane, old);
                                }
                            }
                            Ok(())
                        });
                    }
                    let both = t.pair(x, hi);
                    if glc {
                        t.set_vreg(data + 1, lane, zero);
                    }
                    return t.when(ok, |t| {
                        let p = t.qword_ptr(word);
                        let device = t.cu(1);
                        let old = t.m.emit(opcode, t.u64t, &[p, device, zero, both]);
                        if glc {
                            let lo = t.lo(old);
                            let hi = t.hi(old);
                            t.set_vreg(data, lane, lo);
                            t.set_vreg(data + 1, lane, hi);
                        }
                        Ok(())
                    });
                }
                return t.when(ok, |t| {
                    let p = t.window_ptr(word);
                    let old = match atomic {
                        None => t.atomic_float(
                            p,
                            x,
                            i.name() == "BUFFER_ATOMIC_FMAX",
                            super::atomic::Target::Buffer,
                        ),
                        Some(o @ op::ATOMIC_COMPARE_EXCHANGE) => {
                            let cmp = t.vreg(data + 1, lane);
                            let scope = t.cu(1);
                            t.m.emit(o, t.u32t, &[p, scope, zero, zero, x, cmp])
                        }
                        Some(o) => t.atomic(o, p, x),
                    };
                    if glc {
                        t.set_vreg(data, lane, old);
                    }
                    Ok(())
                });
            }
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

    /// RDNA 2 Table 31: a bound resource supplies the address and bounds,
    /// not the instruction's channel layout or selection.
    pub(super) fn mtbuf_shape(i: &Inst) -> Res<(u32, u32, BufferElement)> {
        let field = |name: &str| match i.field(name) {
            Some(value) => Ok(value),
            None => unsupported(i, &format!("no {name} field")),
        };
        let opcode = u32::from(i.op().opcode);
        if opcode > 3 {
            return unsupported(i, "MTBUF store or D16");
        }
        let n = opcode + 1;
        let Some(element) = BufferElement::typed(field("FORMAT")?) else {
            return unsupported(i, "MTBUF instruction format");
        };
        if ["GLC", "DLC", "SLC"]
            .iter()
            .any(|key| i.field(key) != Some(0))
        {
            return unsupported(i, "MTBUF cache controls");
        }
        if field("TFE")? != 0 {
            return unsupported(i, "TFE");
        }
        if field("SOFFSET")? != 128 {
            return unsupported(i, "MTBUF scalar offset");
        }
        let q = field("SRSRC")? * 4;
        if q > 104 {
            return unsupported(i, "MTBUF descriptor range");
        }
        if field("VDATA")? + n > 256 {
            return unsupported(i, "MTBUF destination range");
        }
        if field("VADDR")? == 255 && field("IDXEN")? != 0 && field("OFFEN")? != 0 {
            return unsupported(i, "MTBUF address range");
        }
        Ok((q, n, element))
    }

    pub(super) fn wave_mtbuf(&mut self, i: &Inst) -> Res<()> {
        let (q, n, element) = Self::mtbuf_shape(i)?;
        let b = self.buffer(i)?;
        let hi = self.sreg(q + 1);
        let flags = self.opk(op::BITWISE_AND, hi, 1 << 30);
        let flags = self.nz(flags);
        let control = self.opk(op::BITWISE_AND, b.w3, !0x3107_ffff);
        let control = self.nz(control);
        let bad = self.or_b(flags, control);
        let bad = self.or_b(b.bad, bad);
        self.resource_fault(&b, bad, fault::RESOURCE);
        let good = self.not_b(bad);
        let good = self.bound_format(&b, good);
        let bytes = self.cu(element.bytes() as u32);
        self.lanes(b.exec, |t, lane| {
            let (addr, ok) = t.formatted_address(&b, lane, bytes, good, true);
            let values = t.load_typed(addr, element, ok);
            for (c, value) in values.into_iter().take(n as usize).enumerate() {
                t.set_vreg(b.data + c as u32, lane, value);
            }
            Ok(())
        })
    }

    fn bound_format(&mut self, b: &Buf, good: u32) -> u32 {
        let resource = self.opk(op::BITWISE_AND, b.w3, 0x0007_f000);
        let unbound = self.testk(op::I_EQUAL, resource, 0);
        self.resource_fault(b, unbound, fault::BUFFER_FORMAT);
        let bound = self.nz(resource);
        self.and_b(good, bound)
    }

    pub(super) fn formatted_address(
        &mut self,
        b: &Buf,
        lane: u32,
        bytes: u32,
        good: u32,
        wide: bool,
    ) -> (u32, u32) {
        let (idx, off) = self.buffer_address(b, lane, wide);
        let st = self.zext(b.stride);
        let rec = self.op64(op::I_MUL, idx, st);
        let rel = self.op64(op::I_ADD, rec, off);
        let so = self.zext(b.soff);
        let a = self.op64(op::I_ADD, b.base, so);
        let a = self.op64(op::I_ADD, a, rel);
        let num = self.zext(b.num);
        let past = self.test(op::U_GREATER_THAN_EQUAL, idx, num);
        let off_out = self.test(op::U_GREATER_THAN_EQUAL, off, st);
        let oob0 = self.or_b(past, off_out);
        let empty = self.testk(op::I_EQUAL, b.num, 0);
        let sz = self.zext(bytes);
        let end = self.op64(op::I_ADD, rel, so);
        let end = self.op64(op::I_ADD, end, sz);
        let oob3 = self.test(op::U_GREATER_THAN, end, num);
        let mut out = oob3;
        for (k, c) in [(0, oob0), (1, past), (2, empty)] {
            let is = self.testk(op::I_EQUAL, b.oob, k);
            out = self.sel_b(is, c, out);
        }
        let inside = self.not_b(out);
        let ok = self.and_b(inside, good);
        (a, ok)
    }

    /// RDNA 2 Tables 31 and 35: MUBUF uses V# format and DST_SEL;
    /// MTBUF overrides both on a bound resource. Out-of-range elements
    /// return zero except where MUBUF explicitly selects one.
    pub(super) fn mubuf_format(&mut self, i: &Inst, n: u32) -> Res<()> {
        self.formatted_access(i, n, None)
    }

    fn formatted_access(&mut self, i: &Inst, n: u32, directory: Option<[u32; 4]>) -> Res<()> {
        if !(1..=4).contains(&n) {
            return unsupported(i, "D16");
        }
        let b = self.window_buffer(i, directory)?;
        let typed = i.field("FORMAT");
        let fmt = if let Some(format) = typed {
            self.cu(format)
        } else {
            let fmt = self.opk(op::SHIFT_RIGHT_LOGICAL, b.w3, 12);
            self.opk(op::BITWISE_AND, fmt, 0x7f)
        };
        let f = self.format(fmt);
        let unknown = self.not_b(f.valid);
        self.resource_fault(&b, b.bad, fault::RESOURCE);
        self.resource_fault(&b, unknown, fault::IMAGE);
        let good = self.not_b(b.bad);
        let mut good = self.and_b(good, f.valid);
        if typed.is_some() {
            good = self.bound_format(&b, good);
        }
        let bytes = self.format_bytes(f);
        let data = b.data;
        self.lanes(b.exec, |t, lane| {
            let (a, ok) = t.formatted_address(&b, lane, bytes, good, t.live_view);
            if t.live_view {
                for c in 0..n {
                    let addr = t.opk64(op::I_ADD, a, u64::from(4 * c));
                    let value = t.mem_load(addr, 4, ok);
                    t.set_vreg(data + c, lane, value);
                }
                return Ok(());
            }
            let mut vals = t.load_element(a, f, ok);
            if typed.is_some() {
                let alpha = t.testk(op::I_EQUAL, f.comps, 4);
                let zero = t.cu(0);
                vals[3] = t.sel(alpha, vals[3], zero);
            } else {
                let (selected, reserved) = t.dst_sel(b.w3, vals, f);
                t.fault_if(reserved, fault::RESOURCE);
                vals = selected;
            }
            for (c, &v) in vals.iter().take(n as usize).enumerate() {
                t.set_vreg(data + c as u32, lane, v);
            }
            Ok(())
        })
    }
}

/// A MUBUF access's resource (V#) and address fields.
#[derive(Clone, Copy)]
pub(super) struct Buf {
    base: u32,
    stride: u32,
    num: u32,
    w3: u32,
    oob: u32,
    /// Swizzling or ADD_TID, which no access lowers.
    bad: u32,
    soff: u32,
    pub(super) inst_off: u32,
    offen: bool,
    idxen: bool,
    vaddr: u32,
    data: u32,
    exec: u32,
}
