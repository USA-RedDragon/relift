//! AMD Sea Islands §§7–8 and ch. 13. One host invocation owns the entire
//! dispatch and its resident memory window. Visiting active lanes in order
//! serializes each complete read/modify/write, including both words of X2.
//! There is no concurrent host or device observer, cache or sparse page.
use super::{EXEC_LO, Res, Tx, fault, op, stop};

fn range(t: &mut Tx, base: u32, offset: u32, bytes: u64, enabled: u32) -> (u32, u32) {
    let address = t.op64(op::I_ADD, base, offset);
    let wrapped = t.test(op::U_LESS_THAN, address, base);
    let overflow = t.and_b(enabled, wrapped);
    let bits = t.selk(overflow, fault::WRAP, 0);
    t.fault(bits);
    let clean = t.not_b(wrapped);
    let valid = t.and_b(enabled, clean);
    let aligned = t.opk64(op::BITWISE_AND, address, !3);
    let alignment = t.cu(4);
    let size = t.cu64(bytes);
    t.checked_range(aligned, alignment, size, valid)
}

/// Table 7.1 specifies units; use the bit positions from ch. 13. Read
/// both address halves and the offset before writing any overlapping SDST.
pub(super) fn load(
    t: &mut Tx,
    word: u32,
    literal: Option<u32>,
    scalar: &mut [bool; 128],
    full: &mut [bool; 64],
) -> Res<()> {
    let code = (word >> 22) & 31;
    if code > 4 {
        return stop("unsupported SMRD opcode");
    }
    let n = 1usize << code;
    let dst = ((word >> 15) & 127) as usize;
    let base = ((word >> 8) & 126) as usize;
    if !dst.is_multiple_of(n.min(4)) || !(dst + n <= 104 || (dst >= 106 && dst + n <= 108)) {
        return stop("unaligned or reserved SMRD destination");
    }
    if !scalar[base] || !scalar[base + 1] {
        return stop("undefined SMRD address pair");
    }
    let off = word & 255;
    let offset = if word & 256 != 0 {
        t.cu64(u64::from(off) * 4)
    } else if let Some(value) = literal {
        t.cu64(value.into())
    } else if off < 128 && scalar[off as usize] {
        let v = t.sreg(off);
        t.zext(v)
    } else {
        return stop("undefined SMRD byte offset");
    };
    let lo = t.sreg(base as u32);
    let hi = t.sreg(base as u32 + 1);
    let address = t.pair(lo, hi);
    let enabled = t.m.c_bool(true);
    let (ok, start) = range(t, address, offset, 4 * n as u64, enabled);
    for i in dst..dst + n {
        let p = t.opk(op::I_ADD, start, (i - dst) as u32);
        let value = t.window_load(p, ok);
        t.set_sreg(i as u32, value);
        scalar[i] = true;
        full[i / 2] = false;
    }
    Ok(())
}

struct Atomic {
    code: u32,
    size: u32,
    data: u32,
    addr: u32,
    flags: u32,
    resource: u32,
    soffset: u32,
}

fn operand(t: &mut Tx, reg: u32, lane: u32, size: u32) -> u32 {
    let lo = t.vreg(reg, lane);
    if size == 1 {
        t.zext(lo)
    } else {
        let hi = t.vreg(reg + 1, lane);
        t.pair(lo, hi)
    }
}

fn operation(t: &mut Tx, code: u32, size: u32, old: u32, src: u32, compare: u32) -> u32 {
    match code {
        0 => src,
        1 => {
            let eq = t.test(op::I_EQUAL, old, compare);
            t.sel64(eq, src, old)
        }
        2 => t.op64(op::I_ADD, old, src),
        3 => t.op64(op::I_SUB, old, src),
        5..=8 => {
            let bias = if code & 1 != 0 {
                1u64 << (size * 32 - 1)
            } else {
                0
            };
            let a = t.opk64(op::BITWISE_XOR, old, bias);
            let b = t.opk64(op::BITWISE_XOR, src, bias);
            let smaller = t.test(op::U_LESS_THAN, a, b);
            if code <= 6 {
                t.sel64(smaller, old, src)
            } else {
                t.sel64(smaller, src, old)
            }
        }
        9 => t.op64(op::BITWISE_AND, old, src),
        10 => t.op64(op::BITWISE_OR, old, src),
        11 => t.op64(op::BITWISE_XOR, old, src),
        12 => {
            let reset = t.test(op::U_GREATER_THAN_EQUAL, old, src);
            let next = t.opk64(op::I_ADD, old, 1);
            let zero = t.cu64(0);
            t.sel64(reset, zero, next)
        }
        13 => {
            let empty = t.testk64(op::I_EQUAL, old, 0);
            let above = t.test(op::U_GREATER_THAN, old, src);
            let reset = t.or_b(empty, above);
            let next = t.opk64(op::I_SUB, old, 1);
            t.sel64(reset, src, next)
        }
        _ => unreachable!(),
    }
}

/// §8.1.5.2: interleave element-sized pieces within each group of
/// index_stride records. All products use the full address width.
fn swizzle(t: &mut Tx, stride: u32, index: u32, offset: u32, format: u32) -> u32 {
    let mut log = |shift, extra| {
        let x = t.opk(op::SHIFT_RIGHT_LOGICAL, format, shift);
        let x = t.opk(op::BITWISE_AND, x, 3);
        let x = t.opk(op::I_ADD, x, extra);
        t.zext(x)
    };
    let e = log(19, 1);
    let i = log(21, 3);
    let block = t.op64(op::SHIFT_RIGHT_LOGICAL, index, i);
    let row = t.op64(op::SHIFT_LEFT_LOGICAL, block, i);
    let low = t.op64(op::I_SUB, index, row);
    let col = t.op64(op::SHIFT_RIGHT_LOGICAL, offset, e);
    let col = t.op64(op::SHIFT_LEFT_LOGICAL, col, e);
    let rem = t.op64(op::I_SUB, offset, col);
    let a = t.op64(op::I_MUL, row, stride);
    let b = t.op64(op::SHIFT_LEFT_LOGICAL, col, i);
    let c = t.op64(op::SHIFT_LEFT_LOGICAL, low, e);
    let x = t.op64(op::I_ADD, a, b);
    let y = t.op64(op::I_ADD, c, rem);
    t.op64(op::I_ADD, x, y)
}

impl Atomic {
    fn address(&self, t: &mut Tx, lane: u32) -> (u32, u32) {
        let lo = t.sreg(self.resource);
        let upper = t.sreg(self.resource + 1);
        let num = t.sreg(self.resource + 2);
        let fmt = t.sreg(self.resource + 3);
        let hi = t.opk(op::BITWISE_AND, upper, 0xffff);
        let base = t.pair(lo, hi);
        let base = t.op64(op::I_ADD, base, self.soffset);
        let add_tid = t.opk(op::BITWISE_AND, fmt, 1 << 23);
        let tid = t.nz(add_tid);
        let kind = t.opk(op::SHIFT_RIGHT_LOGICAL, fmt, 30);
        let mut bad = t.nz(kind);
        let imm = u64::from(self.flags & 4095);
        let bytes = u64::from(self.size) * 4;
        let (off, inside) = if self.flags & 0x8000 != 0 {
            bad = t.or_b(bad, tid);
            let a = operand(t, self.addr, lane, 2);
            let sum = t.opk64(op::I_ADD, a, imm);
            let wrap = t.test(op::U_LESS_THAN, sum, a);
            bad = t.or_b(bad, wrap);
            (sum, t.m.c_bool(true))
        } else {
            let idx = self.flags & 0x2000 != 0;
            let zero = t.cu(0);
            let index = if idx { t.vreg(self.addr, lane) } else { zero };
            let thread = t.sel(tid, lane, zero);
            let index = t.op(op::I_ADD, index, thread);
            let extra = if self.flags & 0x1000 != 0 {
                t.vreg(self.addr + u32::from(idx), lane)
            } else {
                zero
            };
            let extra = t.zext(extra);
            let offset = t.opk64(op::I_ADD, extra, imm);
            let stride = t.opk(op::SHIFT_RIGHT_LOGICAL, upper, 16);
            let stride = t.opk(op::BITWISE_AND, stride, 0x3fff);
            let raw = t.testk(op::I_EQUAL, stride, 0);
            let stride = t.zext(stride);
            let record = t.test(op::U_LESS_THAN, index, num);
            let index = t.zext(index);
            let linear = t.op64(op::I_MUL, index, stride);
            let linear = t.op64(op::I_ADD, linear, offset);
            let swizzled = swizzle(t, stride, index, offset, fmt);
            let aos = t.testk(op::U_GREATER_THAN_EQUAL, upper, 1 << 31);
            let off = t.sel64(aos, swizzled, linear);
            let byte = t.op64(op::I_ADD, off, self.soffset);
            let num = t.zext(num);
            let in_bytes = t.test(op::U_LESS_THAN, byte, num);
            let within = t.test(op::U_LESS_THAN, offset, stride);
            let within = if idx {
                within
            } else {
                let no_tid = t.not_b(tid);
                t.or_b(no_tid, within)
            };
            let in_records = t.and_b(record, within);
            let inside = t.sel_b(raw, in_bytes, in_records);
            let heap = t.opk(op::BITWISE_AND, fmt, 1 << 26);
            let regular = t.testk(op::I_EQUAL, heap, 0);
            let nonzero = t.nz64(offset);
            let below = t.test(op::U_LESS_THAN, offset, num);
            let valid_heap = t.and_b(nonzero, below);
            let valid = t.or_b(regular, valid_heap);
            (off, t.and_b(inside, valid))
        };
        let fault = t.selk(bad, fault::RESOURCE, 0);
        t.fault(fault);
        let valid = t.not_b(bad);
        let ok = t.and_b(inside, valid);
        range(t, base, off, bytes, ok)
    }

    fn emit(&self, t: &mut Tx, lane: u32) {
        let (ok, k) = self.address(t, lane);
        let lo = t.window_load(k, ok);
        let next = t.opk(op::I_ADD, k, 1);
        let hi = if self.size == 2 {
            t.window_load(next, ok)
        } else {
            t.cu(0)
        };
        let old = t.pair(lo, hi);
        let src = operand(t, self.data, lane, self.size);
        let compare = if self.code == 1 {
            operand(t, self.data + self.size, lane, self.size)
        } else {
            src
        };
        let result = operation(t, self.code, self.size, old, src, compare);
        let low = t.lo(result);
        t.window_store(k, low, None, ok);
        if self.size == 2 {
            let high = t.hi(result);
            t.window_store(next, high, None, ok);
        }
        if self.flags & 0x4000 != 0 {
            t.set_vreg(self.data, lane, lo);
            if self.size == 2 {
                t.set_vreg(self.data + 1, lane, hi);
            }
        }
    }
}

pub(super) fn atomic(
    t: &mut Tx,
    word: u32,
    args: u32,
    scalar: &[bool; 128],
    vector: &[bool; 256],
) -> Res<()> {
    let opcode = (word >> 18) & 127;
    if !matches!(opcode,0x30..=0x33|0x35..=0x3d|0x50..=0x53|0x55..=0x5d)
        || word & 0x02030000 != 0
        || args & (1 << 21) != 0
    {
        return stop("unsupported MUBUF opcode or reserved field");
    }
    let addr = args & 255;
    let data = (args >> 8) & 255;
    let resource = ((args >> 16) & 31) * 4;
    let size = if opcode >= 0x50 { 2 } else { 1 };
    let code = opcode & 15;
    let count = if code == 1 { 2 * size } else { size };
    let addr_count = match (word >> 12) & 11 {
        0 => 0,
        1 | 2 => 1,
        3 | 8 => 2,
        _ => return stop("ADDR64 with IDXEN or OFFEN"),
    };
    let known = |reg: u32, n: u32| (reg..reg + n).all(|i| vector.get(i as usize) == Some(&true));
    if !known(addr, addr_count)
        || !known(data, count)
        || (data == 0 && word & 0x4000 != 0)
        || !(resource..resource + 4).all(|i| scalar[i as usize])
    {
        return stop("undefined MUBUF operands or write to lane index");
    }
    let value = match args >> 24 {
        reg @ 0..=127 if scalar[reg as usize] => t.sreg(reg),
        v @ 128..=192 => t.cu(v - 128),
        v @ 193..=208 => t.cu(192u32.wrapping_sub(v)),
        v @ 240..=247 => {
            t.cu([0.5f32, -0.5, 1., -1., 2., -2., 4., -4.][(v - 240) as usize].to_bits())
        }
        _ => return stop("undefined buffer scalar offset"),
    };
    let soffset = t.zext(value);
    let atomic = Atomic {
        code,
        size,
        data,
        addr,
        flags: word,
        resource,
        soffset,
    };
    let exec = t.sreg(EXEC_LO);
    t.lanes(exec, |t, lane| {
        atomic.emit(t, lane);
        Ok(())
    })
}
