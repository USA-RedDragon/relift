//! PIX1 issue-time loads. A retained input range is authority, not a
//! pointer or V# provenance tag. A single grant must cover the entire read.

use super::super::super::{NULL, Res, Tx, fast_buffer, fast_ranges, fast_scalar as scalar, op};
use super::super::stop;
use crate::lower::Register::{Scalar, Vector};
use crate::lower::RegisterAccess;
use crate::{Inst, Isa};
use scalar::{guard, reject};

mod buffer;
#[cfg(test)]
mod tests;

const POLICY: u32 = 1 << 20;
const SELECTOR: u32 = 1 << 21;
const WRAP: u32 = 1 << 22;
const DENIED: u32 = 1 << 23;
/// Header version of a PIX1 range table; it matches the compact FAST layout.
const RANGE_TABLE: u32 = 2;

/// Set 1 bindings 0 and 1 must both be runtime arrays. Call once, only
/// for a range-using module. The caller owns the other PIX1 header fields.
pub(super) fn init(t: &mut Tx, fault: u32, capacity: u32) -> Res<()> {
    t.range_table = true;
    fast_ranges::init(t, fault, capacity, RANGE_TABLE)?;
    guard(t, fault, |t| {
        for (word, expected) in [(36, 48), (38, 0), (39, 0), (40, 0), (41, 0)] {
            let value = t.load_word(word);
            let bad = t.testk(op::I_NOT_EQUAL, value, expected);
            reject(t, fault, bad, 1 << 15);
        }
        Ok(())
    })
}

pub(super) fn handles(i: &Inst) -> bool {
    matches!(
        i.encoding().name,
        "ENC_SMEM" | "ENC_MUBUF" | "ENC_MTBUF" | "ENC_FLAT_GLBL"
    )
}

#[derive(Clone, Copy)]
enum Kind {
    Scalar,
    Raw,
    Subword(buffer::Element),
    Formatted,
    Typed(u32),
    Global,
}

struct Read {
    kind: Kind,
    root: u32,
    roots: u32,
    offset: u32,
    addr: u32,
    addrs: u32,
    dst: u32,
    words: u32,
}

impl Read {
    fn parse(i: &Inst) -> Res<Self> {
        if i.isa != Isa::Ps5 {
            return Err(stop("PIX1 memory ISA"));
        }
        let [x, y] = [i.raw[0], i.raw[1]];
        let addr = y & 255;
        let read = match i.encoding().name {
            "ENC_SMEM" => {
                let (dst, words) = Tx::pixel_snapshot_span(i)?;
                let root = 2 * (x & 63);
                let roots = if i.name().starts_with("S_BUFFER_") {
                    4
                } else {
                    2
                };
                let offset = y >> 25;
                if !root.is_multiple_of(roots) || !matches!(offset, 0..=107 | NULL) {
                    return Err(stop("PIX1 scalar registers"));
                }
                if x & 0x3e000 != 0 || y & 0x01f0_0003 != 0 {
                    return Err(stop("PIX1 scalar controls or displacement"));
                }
                Self {
                    kind: Kind::Scalar,
                    root,
                    roots,
                    offset,
                    addr: 0,
                    addrs: 0,
                    dst,
                    words,
                }
            }
            "ENC_FLAT_GLBL" => {
                let words = match i.name() {
                    "GLOBAL_LOAD_DWORD" => 1,
                    "GLOBAL_LOAD_DWORDX2" => 2,
                    "GLOBAL_LOAD_DWORDX3" => 3,
                    "GLOBAL_LOAD_DWORDX4" => 4,
                    _ => return Err(stop("PIX1 GLOBAL opcode")),
                };
                if x & 0x0203_f000 != 0x8000 || y & 0x0080_ff00 != 0 {
                    return Err(stop("PIX1 GLOBAL controls"));
                }
                let (root, roots, addrs) = match y >> 16 & 127 {
                    NULL | 127 => (0, 0, 2),
                    s @ 0..=104 if s.is_multiple_of(2) => (s, 2, 1),
                    _ => return Err(stop("PIX1 GLOBAL scalar pair")),
                };
                Self {
                    kind: Kind::Global,
                    root,
                    roots,
                    offset: NULL,
                    addr,
                    addrs,
                    dst: y >> 24,
                    words,
                }
            }
            "ENC_MUBUF" | "ENC_MTBUF" => {
                let (kind, words) = match i.name() {
                    "BUFFER_LOAD_DWORD" => (Kind::Raw, 1),
                    "BUFFER_LOAD_DWORDX2" => (Kind::Raw, 2),
                    "BUFFER_LOAD_DWORDX3" => (Kind::Raw, 3),
                    "BUFFER_LOAD_DWORDX4" => (Kind::Raw, 4),
                    "BUFFER_LOAD_FORMAT_X"
                    | "BUFFER_LOAD_FORMAT_XY"
                    | "BUFFER_LOAD_FORMAT_XYZ"
                    | "BUFFER_LOAD_FORMAT_XYZW" => (Kind::Formatted, u32::from(i.op().opcode) + 1),
                    _ if i.encoding().name == "ENC_MTBUF" => {
                        let (_, words, _) = Tx::mtbuf_shape(i)?;
                        (
                            Kind::Typed(
                                i.field("FORMAT").ok_or_else(|| stop("PIX1 MTBUF format"))?,
                            ),
                            words,
                        )
                    }
                    _ => buffer::shape(i.name())?,
                };
                if i.encoding().name == "ENC_MUBUF"
                    && (x & 0xfc03_c000 != 0xe000_0000 || y & 0x00e0_0000 != 0)
                {
                    return Err(stop("PIX1 MUBUF controls"));
                }
                let offset = y >> 24;
                if !matches!(offset, 0..=105 | 128..=208) {
                    return Err(stop("PIX1 buffer offset"));
                }
                Self {
                    kind,
                    root: (y >> 16 & 31) * 4,
                    roots: 4,
                    offset,
                    addr,
                    addrs: ((x >> 12) & 3).count_ones(),
                    dst: y >> 8 & 255,
                    words,
                }
            }
            _ => return Err(stop("PIX1 memory encoding")),
        };
        let limit = if matches!(read.kind, Kind::Scalar) {
            108
        } else {
            106
        };
        if read.root + read.roots > limit
            || read.addr + read.addrs > 256
            || read.dst + read.words > 256
        {
            return Err(stop("PIX1 memory register span"));
        }
        Ok(read)
    }
}

/// Data operands only. EXEC and scalar issue predicates belong to control
/// flow. Snapshot all sources before recording any overlapping destination.
pub(super) fn access(i: &Inst) -> Res<RegisterAccess> {
    let r = Read::parse(i)?;
    let mut row = RegisterAccess::default();
    for s in r.root..r.root + r.roots {
        row.record(Scalar(s), false);
    }
    if r.offset < 108 {
        row.record(Scalar(r.offset), false);
    }
    for v in r.addr..r.addr + r.addrs {
        row.record(Vector(v), false);
    }
    for d in r.dst..r.dst + r.words {
        row.record(
            if matches!(r.kind, Kind::Scalar) {
                Scalar(d)
            } else {
                Vector(d)
            },
            true,
        );
    }
    Ok(row)
}

/// Only on a proven issue, including any helper that participates. Never
/// report from here: the caller must suppress later effects and report the
/// sticky failure only from real invocations, before any possible kill.
pub(super) fn emit(t: &mut Tx, fault: u32, lane: u32, i: &Inst) -> Res<()> {
    if !t.range_table {
        return Err(stop("PIX1 memory without ranges"));
    }
    let r = Read::parse(i)?;
    guard(t, fault, |t| match r.kind {
        Kind::Scalar => r.scalar(t, fault, i),
        Kind::Global => r.global(t, fault, lane, i),
        _ => r.buffer(t, fault, lane, i),
    })
}

impl Read {
    /// RDNA 2 §§7.2.1, 7.5. Keep scalar offsets in signed positive
    /// range. Only stride zero or one has unambiguous byte extent.
    fn scalar(&self, t: &mut Tx, fault: u32, i: &Inst) -> Res<()> {
        let imm = i.raw[1] & 0xfffff;
        let offset = t.sreg(self.offset);
        let large = t.testk(op::U_GREATER_THAN, offset, i32::MAX as u32 - imm);
        reject(t, fault, large, scalar::WRAP);
        if self.roots == 4 {
            let hi = t.sreg(self.root + 1);
            let invalid = t.testk(op::U_GREATER_THAN_EQUAL, hi, 2 << 16);
            reject(t, fault, invalid, scalar::POLICY);
        }
        if self.roots == 4 || self.offset == NULL {
            return scalar::emit(t, fault, i);
        }
        let lo = t.sreg(self.root);
        let hi = t.sreg(self.root + 1);
        let high = t.testk(op::U_GREATER_THAN_EQUAL, hi, 1 << 16);
        reject(t, fault, high, scalar::WRAP);
        let bits = t.op(op::BITWISE_OR, lo, offset);
        let low = t.opk(op::BITWISE_AND, bits, 3);
        let bad = t.nz(low);
        reject(t, fault, bad, scalar::ALIGN);
        let root = t.pair(lo, hi);
        let delta = t.opk(op::I_ADD, offset, imm);
        let delta = t.zext(delta);
        let address = t.op64(op::I_ADD, root, delta);
        self.contiguous(t, fault, address, None)
    }

    /// RDNA 2 §§9.1, 9.4. Both address forms require global 64-bit
    /// mode. A negative result fails the unsigned 48-bit span test.
    fn global(&self, t: &mut Tx, fault: u32, lane: u32, i: &Inst) -> Res<()> {
        let v = t.vreg(self.addr, lane);
        let (root, sum) = if self.roots == 0 {
            let hi = t.vreg(self.addr + 1, lane);
            let base = t.pair(v, hi);
            (base, base)
        } else {
            let lo = t.sreg(self.root);
            let hi = t.sreg(self.root + 1);
            let base = t.pair(lo, hi);
            let delta = t.zext(v);
            (base, t.op64(op::I_ADD, base, delta))
        };
        let bad = t.testk64(op::U_GREATER_THAN_EQUAL, root, 1 << 48);
        reject(t, fault, bad, scalar::WRAP);
        let offset = i64::from((i.raw[0] << 20) as i32 >> 20);
        let address = t.opk64(op::I_ADD, sum, offset as u64);
        self.contiguous(t, fault, address, Some(lane))
    }

    fn contiguous(&self, t: &mut Tx, fault: u32, address: u32, lane: Option<u32>) -> Res<()> {
        let bytes = t.cu64(u64::from(self.words * 4));
        let yes = t.m.c_bool(true);
        let first = fast_ranges::check(t, fault, address, bytes, yes);
        guard(t, fault, |t| {
            for c in 0..self.words {
                let at = t.opk(op::I_ADD, first, c);
                let ptr = t.window_ptr(at);
                let value = t.ld(ptr);
                if let Some(lane) = lane {
                    t.set_vreg(self.dst + c, lane, value);
                } else {
                    t.set_sreg(self.dst + c, value);
                }
            }
            Ok(())
        })
    }

    /// Same descriptor and numeric conversion as FAST. Keep its buffer
    /// fault classes, but preflight only this invocation, never its peers.
    fn buffer(&self, t: &mut Tx, fault: u32, lane: u32, i: &Inst) -> Res<()> {
        let local = t.var(0);
        let words = std::array::from_fn(|c| t.sreg(self.root + c as u32));
        let d = scalar::descriptor(t, local, words);
        let raw = t.testk(op::I_EQUAL, d.mode, 3);
        let wide = t.testk(op::U_GREATER_THAN, d.stride, 1);
        let absent = t.testk(op::I_EQUAL, d.stride, 0);
        let bad = t.sel_b(raw, wide, absent);
        reject(t, local, bad, POLICY);
        let number = t.opk(op::SHIFT_RIGHT_LOGICAL, d.policy, 12);
        let number = t.opk(op::BITWISE_AND, number, 127);
        let unbound = t.testk(op::I_EQUAL, number, 0);
        reject(t, local, unbound, POLICY);
        let buf = t.buffer(i)?;
        if i.raw[0] & 0x1000 != 0 {
            let reg = self.addr + ((i.raw[0] >> 13) & 1);
            let off = t.vreg(reg, lane);
            let last = if matches!(self.kind, Kind::Raw) {
                4 * (self.words - 1)
            } else {
                0
            };
            let overflow = t.testk(op::U_GREATER_THAN, off, u32::MAX - buf.inst_off - last);
            reject(t, local, overflow, WRAP);
        }
        if let Kind::Subword(element) = self.kind {
            guard(t, local, |t| self.subword(t, local, lane, buf, d, element))?;
        } else if matches!(self.kind, Kind::Raw) {
            guard(t, local, |t| self.raw(t, local, lane, buf, d))?;
        } else {
            let typed = matches!(self.kind, Kind::Typed(_));
            let number = if let Kind::Typed(format) = self.kind {
                t.cu(format)
            } else {
                number
            };
            let fmt = t.format(number);
            let unknown = t.not_b(fmt.valid);
            reject(t, local, unknown, POLICY);
            if !typed {
                let zero = t.cu(0);
                let reserved = t.dst_sel(d.policy, [zero; 4], fmt).1;
                reject(t, local, reserved, SELECTOR);
            }
            guard(t, local, |t| {
                let bytes = t.format_bytes(fmt);
                let yes = t.m.c_bool(true);
                let (address, fetch) = t.formatted_address(&buf, lane, bytes, yes, true);
                let lo = t.lo(address);
                let within = t.opk(op::BITWISE_AND, lo, 3);
                let small = t.testk(op::U_LESS_THAN, bytes, 4);
                let four = t.cu(4);
                let align = t.sel(small, bytes, four);
                let mask = t.opk(op::I_SUB, align, 1);
                let low = t.op(op::BITWISE_AND, within, mask);
                let bad = t.nz(low);
                let bad = t.and_b(fetch, bad);
                reject(t, local, bad, POLICY);
                let start = t.opk64(op::BITWISE_AND, address, !3);
                let span = t.sel(small, four, bytes);
                let first = preflight(t, local, d, start, span, fetch);
                guard(t, local, |t| {
                    let mut values = std::array::from_fn(|j| {
                        let present = t.testk(op::U_GREATER_THAN, bytes, 4 * j as u32);
                        let read = t.and_b(fetch, present);
                        let at = t.opk(op::I_ADD, first, j as u32);
                        t.window_load(at, read)
                    });
                    let shift = t.opk(op::SHIFT_LEFT_LOGICAL, within, 3);
                    values[0] = t.op(op::SHIFT_RIGHT_LOGICAL, values[0], shift);
                    let mut out = fast_buffer::channels(t, fmt, values, fetch);
                    if typed {
                        let alpha = t.testk(op::I_EQUAL, fmt.comps, 4);
                        let zero = t.cu(0);
                        out[3] = t.sel(alpha, out[3], zero);
                    } else {
                        out = t.dst_sel(d.policy, out, fmt).0;
                    }
                    for (c, v) in out.into_iter().take(self.words as usize).enumerate() {
                        t.set_vreg(self.dst + c as u32, lane, v);
                    }
                    Ok(())
                })
            })?;
        }
        let reason = t.ld(local);
        for (mask, bit) in [
            (scalar::POLICY | scalar::ALIGN | POLICY, POLICY),
            (SELECTOR, SELECTOR),
            (scalar::WRAP | WRAP, WRAP),
            (scalar::DENIED, DENIED),
        ] {
            let class = t.opk(op::BITWISE_AND, reason, mask);
            let bad = t.nz(class);
            reject(t, fault, bad, bit);
        }
        Ok(())
    }

    /// Table 35 gives independent raw dword bounds. With linear offsets
    /// and no wrap, the in-bounds words form a prefix. Demand a single
    /// grant for that whole prefix before touching the packed window.
    fn raw(
        &self,
        t: &mut Tx,
        fault: u32,
        lane: u32,
        mut buf: crate::lower::vmem::Buf,
        d: scalar::Descriptor,
    ) -> Res<()> {
        let four = t.cu(4);
        let yes = t.m.c_bool(true);
        let (start, fetch) = t.formatted_address(&buf, lane, four, yes, true);
        let mut bytes = t.selk(fetch, 4, 0);
        for c in 1..self.words {
            buf.inst_off += 4;
            let (_, inside) = t.formatted_address(&buf, lane, four, yes, true);
            let more = t.selk(inside, 4, 0);
            bytes = t.op(op::I_ADD, bytes, more);
            let last = t.opk(op::I_MUL, more, c + 1);
            let gap = t.test(op::U_LESS_THAN, bytes, last);
            reject(t, fault, gap, POLICY);
        }
        let first = preflight(t, fault, d, start, bytes, fetch);
        guard(t, fault, |t| {
            for c in 0..self.words {
                let present = t.testk(op::U_GREATER_THAN, bytes, 4 * c);
                let at = t.opk(op::I_ADD, first, c);
                let value = t.window_load(at, present);
                t.set_vreg(self.dst + c, lane, value);
            }
            Ok(())
        })
    }
}

fn preflight(
    t: &mut Tx,
    fault: u32,
    d: scalar::Descriptor,
    start: u32,
    bytes: u32,
    fetch: u32,
) -> u32 {
    let size = t.zext(bytes);
    let end = t.op64(op::I_ADD, start, size);
    let bound = t.op64(op::I_ADD, d.base, d.bytes);
    let past = t.test(op::U_GREATER_THAN, end, bound);
    let bad = t.and_b(fetch, past);
    reject(t, fault, bad, POLICY);
    fast_ranges::check(t, fault, start, size, fetch)
}
