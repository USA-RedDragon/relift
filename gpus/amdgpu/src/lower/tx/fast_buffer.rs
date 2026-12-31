//! Reached, ready Wave64 MUBUF reads. Preflight the whole wave before
//! accessing binding 1. The dispatcher owns path, operand and wait proofs.

use super::fast_entry::{Hooks, Wave, lower};
use super::fast_scalar::{self as scalar, Descriptor, guard, reject};
use super::{EXEC_LO, Inst, LowerError, Options, Res, Tx, op, unsupported};
use crate::lower::format::Fmt;
use crate::lower::vmem::Buf;
use crate::{Decode, Isa};

const POLICY: u32 = 1 << 20;
const SELECTOR: u32 = 1 << 21;
const WRAP: u32 = 1 << 22;
const DENIED: u32 = 1 << 23;

/// Private lane temporaries beyond the architectural file and staged lane.
/// The window is at most u32::MAX bytes, so no word index is NO_READ.
const INDEX: u32 = 260;
const SHIFT: u32 = INDEX + 4;
const NO_READ: u32 = u32::MAX;

/// RDNA 2 §§8.1, 12 MUBUF opcodes: destination words, not transfer bytes.
/// USHORT (10) zero-extends to one full VGPR. D16 and signed loads stay out.
pub(in crate::lower) fn width(name: &str) -> Option<u32> {
    Some(match name {
        "BUFFER_LOAD_USHORT" | "BUFFER_LOAD_DWORD" | "BUFFER_LOAD_FORMAT_X" => 1,
        "BUFFER_LOAD_DWORDX2" | "BUFFER_LOAD_FORMAT_XY" => 2,
        "BUFFER_LOAD_DWORDX3" | "BUFFER_LOAD_FORMAT_XYZ" => 3,
        "BUFFER_LOAD_DWORDX4" | "BUFFER_LOAD_FORMAT_XYZW" => 4,
        _ => return None,
    })
}

struct Load {
    short: bool,
    quad: u32,
    dst: u32,
    count: u32,
    formatted: bool,
    offset: Option<u32>,
}

impl Load {
    /// RDNA 2 ISA §8.1 Tables 29, 32–35, 37: VADDR holds index before
    /// offset. Tx::buffer supplies unsigned SOFFSET separately; only the
    /// raw byte limit (OOB_SELECT 3) subtracts it from NumRecords.
    /// As in scode32, 106 and 107 read separate wave-local VCC words,
    /// not VCCZ. NULL reads zero without an entry or wait obligation.
    fn parse(i: &Inst, k: usize) -> Res<Self> {
        let [x, y] = [i.raw[0], i.raw[1]];
        if i.isa != Isa::Ps5 || i.encoding().name != "ENC_MUBUF" {
            return unsupported(i, &format!("FAST MUBUF encoding at {k}"));
        }
        let Some(count) = width(i.name()) else {
            return unsupported(i, "FAST MUBUF load opcode");
        };
        let formatted = i.name().starts_with("BUFFER_LOAD_FORMAT_");
        if x & 0xfc03_c000 != 0xe000_0000 || y & 0x00e0_0000 != 0 {
            return unsupported(i, "FAST MUBUF controls");
        }
        if !matches!(y >> 24, 0..=107 | 124..=125 | 128..=208) {
            return unsupported(i, "FAST MUBUF scalar offset");
        }
        let first = y & 255;
        let index = x >> 13 & 1;
        let offset = (x & 0x1000 != 0).then_some(first + index);
        if offset == Some(256) {
            return unsupported(i, "FAST MUBUF address range");
        }
        let quad = (y >> 16 & 31) * 4;
        let dst = y >> 8 & 255;
        if quad + 4 > 106 || dst + count > 256 {
            return unsupported(i, "FAST MUBUF register range");
        }
        Ok(Self {
            short: i.name() == "BUFFER_LOAD_USHORT",
            quad,
            dst,
            count,
            formatted,
            offset,
        })
    }

    fn layout(&self, t: &mut Tx, fault: u32, d: Descriptor) -> Option<Fmt> {
        let raw = t.testk(op::I_EQUAL, d.mode, 3);
        let too_large = t.testk(op::U_GREATER_THAN, d.stride, 1);
        let absent = t.testk(op::I_EQUAL, d.stride, 0);
        let bad = t.sel_b(raw, too_large, absent);
        reject(t, fault, bad, POLICY);
        let number = t.opk(op::SHIFT_RIGHT_LOGICAL, d.policy, 12);
        let number = t.opk(op::BITWISE_AND, number, 127);
        if !self.formatted {
            let unbound = t.testk(op::I_EQUAL, number, 0);
            reject(t, fault, unbound, POLICY);
            return None;
        }
        let fmt = t.format(number);
        let invalid = t.not_b(fmt.valid);
        reject(t, fault, invalid, POLICY);
        let zero = t.cu(0);
        let reserved = t.dst_sel(d.policy, [zero; 4], fmt).1;
        reject(t, fault, reserved, SELECTOR);
        Some(fmt)
    }
}

struct Plan {
    desc: Descriptor,
    buf: Buf,
    fault: u32,
    bytes: u32,
    fmt: Option<Fmt>,
}

impl Plan {
    /// §8.1.5 Table 35 notes 1–4: raw dwords have independent bounds;
    /// formatted reads check one complete element before selection.
    fn span(&self, t: &mut Tx, lane: u32, c: u32, short: bool) {
        let mut buf = self.buf;
        buf.inst_off += 4 * c;
        let good = t.m.c_bool(true);
        let (addr, fetch) = t.formatted_address(&buf, lane, self.bytes, good, true);
        let low = t.lo(addr);
        let within = t.opk(op::BITWISE_AND, low, 3);
        let small = t.testk(op::U_LESS_THAN, self.bytes, 4);
        let four = t.cu(4);
        let alignment = t.sel(small, self.bytes, four);
        let mask = t.opk(op::I_SUB, alignment, 1);
        let residue = t.op(op::BITWISE_AND, within, mask);
        let unaligned = t.nz(residue);
        let bad = t.and_b(fetch, unaligned);
        reject(t, self.fault, bad, POLICY);
        let start = t.opk64(op::BITWISE_AND, addr, !3);
        let size = t.sel(small, four, self.bytes);
        let size = t.zext(size);
        let first = scalar::check(t, self.fault, start, size, fetch);
        let end = t.op64(op::I_ADD, start, size);
        let bound = t.op64(op::I_ADD, self.desc.base, self.desc.bytes);
        let past = t.test(op::U_GREATER_THAN, end, bound);
        let bad = t.and_b(fetch, past);
        reject(t, self.fault, bad, POLICY);
        let absent = t.cu(NO_READ);
        if self.fmt.is_some() || short {
            let shift = t.opk(op::SHIFT_LEFT_LOGICAL, within, 3);
            let p = t.array_ptr(SHIFT, lane);
            t.st(p, shift);
        }
        if self.fmt.is_some() {
            for j in 0..4 {
                let present = t.testk(op::U_GREATER_THAN, self.bytes, 4 * j);
                let read = t.and_b(fetch, present);
                let index = t.opk(op::I_ADD, first, j);
                let index = t.sel(read, index, absent);
                let p = t.array_ptr(INDEX + j, lane);
                t.st(p, index);
            }
        } else {
            let index = t.sel(fetch, first, absent);
            let p = t.array_ptr(INDEX + c, lane);
            t.st(p, index);
        }
    }

    fn access(&self, t: &mut Tx, lane: u32, load: &Load) {
        let zero = t.cu(0);
        let mut words = [zero; 4];
        let n = if self.fmt.is_some() { 4 } else { load.count };
        let mut valid = t.m.c_bool(false);
        for (c, word) in words.iter_mut().take(n as usize).enumerate() {
            let p = t.array_ptr(INDEX + c as u32, lane);
            let index = t.ld(p);
            let read = t.testk(op::I_NOT_EQUAL, index, NO_READ);
            if c == 0 {
                valid = read;
            }
            *word = t.window_load(index, read);
        }
        if self.fmt.is_some() || load.short {
            let p = t.array_ptr(SHIFT, lane);
            let shift = t.ld(p);
            words[0] = t.op(op::SHIFT_RIGHT_LOGICAL, words[0], shift);
        }
        if load.short {
            words[0] = t.opk(op::BITWISE_AND, words[0], 0xffff);
        }
        if let Some(fmt) = self.fmt {
            let rgba = channels(t, fmt, words, valid);
            words = t.dst_sel(self.desc.policy, rgba, fmt).0;
        }
        for (c, word) in words.into_iter().take(load.count as usize).enumerate() {
            t.set_vreg(load.dst + c as u32, lane, word);
        }
    }
}

/// Tx::format admits uniform 8/16/32-bit fields only. Unpack checked
/// words, then use the same numeric conversion and missing alpha as VMEM.
pub(super) fn channels(t: &mut Tx, fmt: Fmt, words: [u32; 4], valid: u32) -> [u32; 4] {
    let zero = t.cu(0);
    let one = t.format_one(fmt);
    let full = t.cu(u32::MAX);
    let width = t.cu(32);
    let pad = t.op(op::I_SUB, width, fmt.bits);
    let mask = t.op(op::SHIFT_RIGHT_LOGICAL, full, pad);
    std::array::from_fn(|c| {
        let bit = t.opk(op::I_MUL, fmt.bits, c as u32);
        let index = t.opk(op::SHIFT_RIGHT_LOGICAL, bit, 5);
        let shift = t.opk(op::BITWISE_AND, bit, 31);
        let mut w = words[0];
        for (k, word) in words.into_iter().enumerate().skip(1) {
            let sel = t.testk(op::I_EQUAL, index, k as u32);
            w = t.sel(sel, word, w);
        }
        let raw = t.op(op::SHIFT_RIGHT_LOGICAL, w, shift);
        let raw = t.op(op::BITWISE_AND, raw, mask);
        let value = t.decode(raw, fmt);
        let present = t.testk(op::U_GREATER_THAN, fmt.comps, c as u32);
        let value = t.sel(present, value, if c == 3 { one } else { zero });
        t.sel(valid, value, zero)
    })
}

pub(super) fn emit(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    let load = Load::parse(i, k)?;
    let active = t.mask_union(EXEC_LO);
    let any = t.nz(active);
    let healthy = wave.ok(t);
    let run = t.and_b(any, healthy);
    t.when(run, |t| {
        let fault = t.var(0);
        let words = std::array::from_fn(|j| t.sreg(load.quad + j as u32));
        let desc = scalar::descriptor(t, fault, words);
        let fmt = load.layout(t, fault, desc);
        let bytes = match fmt {
            Some(f) => t.format_bytes(f),
            None => t.cu(if load.short { 2 } else { 4 }),
        };
        let buf = t.buffer(i)?;
        let plan = Plan {
            desc,
            buf,
            fault,
            bytes,
            fmt,
        };
        let exec = t.sreg(EXEC_LO);
        guard(t, fault, |t| {
            t.lanes(exec, |t, lane| {
                if let Some(reg) = load.offset {
                    let offset = t.vreg(reg, lane);
                    let overflow = t.testk(op::U_GREATER_THAN, offset, u32::MAX - buf.inst_off);
                    reject(t, fault, overflow, WRAP);
                }
                let spans = if load.formatted { 1 } else { load.count };
                for c in 0..spans {
                    plan.span(t, lane, c, load.short);
                }
                Ok(())
            })
        })?;
        let first = t.ld(fault);
        for (reason, bits) in [
            (scalar::POLICY | scalar::ALIGN | POLICY, POLICY),
            (SELECTOR, SELECTOR),
            (scalar::WRAP | WRAP, WRAP),
            (scalar::DENIED, DENIED),
        ] {
            let mask = t.opk(op::BITWISE_AND, first, reason);
            let bad = t.nz(mask);
            wave.fail(t, bad, bits);
        }
        guard(t, fault, |t| {
            t.lanes(exec, |t, lane| {
                plan.access(t, lane, &load);
                Ok(())
            })
        })
    })
}

impl Options {
    /// Single-wave diagnostic, not a guest translator. Move s4:7 to s8:11
    /// word by word, then skip the supplied load when entry SCC is set.
    /// FAST v1 users `[4,5,6,7,0,1,2,8,9,10,11]`, full rows `[5,10,11,12,13]`. Expose
    /// v10:13 in scratch at 16 + 64 * component + lane, including on fault.
    pub fn fast_buffer_audit(pair: [u32; 2]) -> Res<Vec<u32>> {
        let program = Isa::Ps5
            .decode_all(&[
                0xbe88_0304,
                0xbe89_0305,
                0xbe8a_0306,
                0xbe8b_0307,
                0xbf8a_0000,
                0xbf85_0002,
                pair[0],
                pair[1],
                0xbf81_0000,
            ])
            .map_err(|e| LowerError::Unsupported(format!("FAST MUBUF fixture: {e}")))?;
        if program.len() != 8 || program[6].encoding().name != "ENC_MUBUF" {
            return Err(LowerError::Unsupported(
                "FAST MUBUF fixture operands".into(),
            ));
        }
        let load = Load::parse(&program[6], 6)?;
        if pair[1] != 0x8002_0a05 || load.offset == Some(6) {
            return unsupported(&program[6], "FAST MUBUF fixture registers");
        }
        let hooks = Hooks {
            emit: Some(|t, wave, k, i| {
                if k < 4 && i.name() == "S_MOV_B32" {
                    t.salu(i)
                } else {
                    emit(t, wave, k, i)
                }
            }),
            commit: Some(|t, wave| {
                let size = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[wave.scratch, 0]);
                let fits = t.testk(op::U_GREATER_THAN_EQUAL, size, 16 + 4 * 64);
                t.when(fits, |t| {
                    let all = t.cu(u32::MAX);
                    t.masked_lanes(all, Some(all), |t, lane| {
                        for c in 0..4 {
                            let value = t.vreg(10 + c, lane);
                            let at = t.opk(op::I_ADD, lane, 16 + 64 * c);
                            wave.store(t, at, value);
                        }
                        Ok(())
                    })
                })
            }),
            ..Hooks::default()
        };
        let rows = [5, 10, 11, 12, 13].map(|reg| (reg, u64::MAX));
        lower(
            &program,
            1,
            &[4, 5, 6, 7, 0, 1, 2, 8, 9, 10, 11],
            &rows,
            hooks,
        )
    }
}
