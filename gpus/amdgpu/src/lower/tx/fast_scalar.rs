//! FAST scalar loads. The caller proves issue, ready operands and retirement.
//! The host retains one contiguous, immutable, readable non-target grant.

use super::{Inst, LowerError, NULL, Options, Res, Tx, op, unsupported};
use crate::{Decode, Isa};

pub(super) const POLICY: u32 = 1 << 16;
pub(super) const ALIGN: u32 = 1 << 17;
pub(super) const WRAP: u32 = 1 << 18;
pub(super) const DENIED: u32 = 1 << 19;
const LIMIT: u64 = 1 << 48;
const GRANT: u32 = 7;

/// Preserve any earlier reason, including faults from other instruction classes.
pub(super) fn reject(t: &mut Tx, fault: u32, bad: u32, reason: u32) {
    let old = t.ld(fault);
    let clear = t.testk(op::I_EQUAL, old, 0);
    let first = t.and_b(clear, bad);
    let bits = t.cu(reason);
    let next = t.sel(first, bits, old);
    t.st(fault, next);
}

pub(super) fn guard(t: &mut Tx, fault: u32, body: impl FnOnce(&mut Tx) -> Res<()>) -> Res<()> {
    let bits = t.ld(fault);
    let clear = t.testk(op::I_EQUAL, bits, 0);
    t.when(clear, body)
}

#[derive(Clone, Copy)]
pub(super) struct Descriptor {
    pub(super) base: u32,
    pub(super) bytes: u32,
    pub(super) records: u32,
    pub(super) stride: u32,
    pub(super) mode: u32,
    pub(super) policy: u32,
}

/// Common linear V# fields. The instruction class must check the remaining
/// format, bounds, stride and selector rules before issuing a fetch.
pub(super) fn descriptor(
    t: &mut Tx,
    fault: u32,
    [lo, hi, records, policy]: [u32; 4],
) -> Descriptor {
    let upper = t.opk(op::BITWISE_AND, hi, 0xffff);
    let base = t.pair(lo, upper);
    let stride = t.opk(op::SHIFT_RIGHT_LOGICAL, hi, 16);
    let nonzero = t.nz(stride);
    let one = t.cu(1);
    let scale = t.sel(nonzero, stride, one);
    let scale = t.zext(scale);
    let count = t.zext(records);
    let bytes = t.op64(op::I_MUL, count, scale);
    let mode = t.opk(op::SHIFT_RIGHT_LOGICAL, policy, 28);
    let mode = t.opk(op::BITWISE_AND, mode, 3);
    let d = Descriptor {
        base,
        bytes,
        records,
        stride,
        mode,
        policy,
    };
    let swizzle = t.testk(op::U_GREATER_THAN_EQUAL, d.stride, 1 << 14);
    let reserved = t.opk(op::BITWISE_AND, policy, !0x3107_ffff);
    let bad = t.nz(reserved);
    let unsupported = t.or_b(swizzle, bad);
    reject(t, fault, unsupported, POLICY);
    let low = t.opk(op::BITWISE_AND, lo, 3);
    let unaligned = t.nz(low);
    reject(t, fault, unaligned, ALIGN);
    let end = t.op64(op::I_ADD, base, bytes);
    let wrap = t.testk64(op::U_GREATER_THAN, end, LIMIT);
    reject(t, fault, wrap, WRAP);
    d
}

/// Set 0 binding 0: base lo/hi, byte length and host authority at 34..38.
/// Binding 1 must match exactly. A guest OOB zero has fetch=false and
/// needs no host grant. Use indices only in a subsequent guarded fetch.
pub(super) fn check(t: &mut Tx, fault: u32, address: u32, size: u32, fetch: u32) -> u32 {
    if t.range_table {
        return super::fast_ranges::check(t, fault, address, size, fetch);
    }
    if t.kat || t.live_view || t.guarded || t.image_target {
        reject(t, fault, fetch, DENIED);
        return t.cu(0);
    }
    let (base, actual) = t.window();
    let len = t.load_word(36);
    let flags = t.load_word(37);
    let length = t.zext(len);
    let combined = t.op64(op::BITWISE_OR, address, size);
    let window = t.op64(op::BITWISE_OR, base, length);
    let combined = t.op64(op::BITWISE_OR, combined, window);
    let low = t.opk64(op::BITWISE_AND, combined, 3);
    let misaligned = t.nz64(low);
    let bad = t.and_b(fetch, misaligned);
    reject(t, fault, bad, ALIGN);
    for (start, span) in [(address, size), (base, length)] {
        let limit = t.cu64(LIMIT);
        let room = t.op64(op::I_SUB, limit, span);
        let large = t.test(op::U_GREATER_THAN, span, limit);
        let outside = t.test(op::U_GREATER_THAN, start, room);
        let wrap = t.or_b(large, outside);
        let bad = t.and_b(fetch, wrap);
        reject(t, fault, bad, WRAP);
    }
    let missing = t.testk(op::I_NOT_EQUAL, flags, GRANT);
    let mismatch = t.test(op::I_NOT_EQUAL, actual, length);
    let invalid = t.or_b(missing, mismatch);
    let empty = t.testk64(op::I_EQUAL, size, 0);
    let invalid = t.or_b(invalid, empty);
    let before = t.test(op::U_LESS_THAN, address, base);
    let invalid = t.or_b(invalid, before);
    let relative = t.op64(op::I_SUB, address, base);
    let short = t.test(op::U_LESS_THAN, length, size);
    let room = t.op64(op::I_SUB, length, size);
    let past = t.test(op::U_GREATER_THAN, relative, room);
    let outside = t.or_b(short, past);
    let denied = t.or_b(invalid, outside);
    let bad = t.and_b(fetch, denied);
    reject(t, fault, bad, DENIED);
    let index = t.opk64(op::SHIFT_RIGHT_LOGICAL, relative, 2);
    t.lo(index)
}

/// RDNA 2 §7.5 gives no scalar OOB result. Match the NGG scalar request
/// contract: OOB3 with a complete linear span or stop, never invent data.
fn buffer(t: &mut Tx, fault: u32, root: u32, delta: u32, size: u32) -> u32 {
    let words = std::array::from_fn(|k| t.sreg(root + k as u32));
    let d = descriptor(t, fault, words);
    let mode = t.testk(op::I_NOT_EQUAL, d.mode, 3);
    let extra = t.opk(op::BITWISE_AND, d.policy, 1 << 24);
    let extra = t.nz(extra);
    let invalid = t.or_b(mode, extra);
    let empty = t.testk(op::I_EQUAL, d.records, 0);
    let invalid = t.or_b(invalid, empty);
    reject(t, fault, invalid, POLICY);
    let end = t.op64(op::I_ADD, delta, size);
    let past = t.test(op::U_GREATER_THAN, end, d.bytes);
    reject(t, fault, past, POLICY);
    d.base
}

/// Issue at any EXEC. Capture all source words before modifying SDATA.
pub(super) fn emit(t: &mut Tx, fault: u32, i: &Inst) -> Res<()> {
    if i.isa != Isa::Ps5
        || i.encoding().name != "ENC_SMEM"
        || i.raw[0] & 0x3e000 != 0
        || i.raw[1] & 0x01e0_0000 != 0
    {
        return unsupported(i, "FAST scalar controls");
    }
    let Some(opcode @ (0..=4 | 8..=12)) = i.field("OP") else {
        return unsupported(i, "FAST scalar opcode");
    };
    let (dst, count) = Tx::pixel_snapshot_span(i)?;
    let root = 2 * (i.raw[0] & 63);
    let buffered = opcode >= 8;
    let width = if buffered { 4 } else { 2 };
    if root + width > 108 || !root.is_multiple_of(width) {
        return unsupported(i, "FAST scalar base");
    }
    let source = i.raw[1] >> 25;
    if source != NULL && (!buffered || source > 107) {
        return unsupported(i, "FAST scalar offset");
    }
    let displacement = i64::from((i.raw[1] << 11) as i32 >> 11);
    guard(t, fault, |t| {
        let reg = t.sreg(source);
        let reg = t.zext(reg);
        let delta = t.opk64(op::I_ADD, reg, displacement as u64);
        let negative = t.testk64(op::S_LESS_THAN, delta, 0);
        reject(t, fault, negative, WRAP);
        let low = t.opk64(op::BITWISE_AND, delta, 3);
        let misaligned = t.nz64(low);
        reject(t, fault, misaligned, ALIGN);
        let size = t.cu64(u64::from(count) * 4);
        let base = if buffered {
            buffer(t, fault, root, delta, size)
        } else {
            let lo = t.sreg(root);
            let hi = t.sreg(root + 1);
            let invalid = t.testk(op::U_GREATER_THAN_EQUAL, hi, 1 << 16);
            reject(t, fault, invalid, WRAP);
            t.pair(lo, hi)
        };
        let address = t.op64(op::I_ADD, base, delta);
        let fetch = t.m.c_bool(true);
        let first = check(t, fault, address, size, fetch);
        guard(t, fault, |t| {
            for k in 0..count {
                let index = t.opk(op::I_ADD, first, k);
                let ptr = t.window_ptr(index);
                let value = t.m.emit(op::LOAD, t.u32t, &[ptr]);
                t.set_sreg(dst + k, value);
            }
            Ok(())
        })
    })
}

impl Options {
    /// Standalone one-worker audit of straight-line PS5 scalar issues, not
    /// a launch or draw. Binding 0 words 64..172 are the supplied SGPRs
    /// and their final values; word 63 receives the first fault. Binding 1
    /// and words 34..38 use the checked read ABI. Each load must be followed
    /// by a complete drain. Only ordinary SGPR copies may intervene between
    /// drained loads. Dispatch exactly one group and discard on any fault.
    pub fn fast_scalar_audit(words: &[u32]) -> Res<Vec<u32>> {
        let program = Isa::Ps5
            .decode_all(words)
            .map_err(|e| LowerError::Unsupported(e.to_string()))?;
        let mut options = Self::compute_wave(0, [64, 1, 1], 0, 0);
        options.wave64 = true;
        let mut t = Tx::new(&options);
        let void = t.m.t_void();
        let ty = t.m.t_fn(void);
        let main = t.m.id();
        let entry = t.m.id();
        t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
        t.m.emit_void(op::LABEL, &[entry]);
        let splice = t.m.body.len();
        let fault = t.var(0);
        for k in 0..108 {
            let value = t.load_word(64 + k);
            t.set_sreg(k, value);
        }
        let mut body = program.iter();
        let mut issued = false;
        while let Some(i) = body.next() {
            if matches!(i.name(), "S_MOV_B32" | "S_MOV_B64") {
                let width = if i.name() == "S_MOV_B64" { 2 } else { 1 };
                if [i.raw[0] & 255, i.raw[0] >> 16 & 127]
                    .into_iter()
                    .any(|r| r + width > 108 || !r.is_multiple_of(width))
                {
                    return unsupported(i, "FAST scalar audit copy");
                }
                guard(&mut t, fault, |t| t.salu(i))?;
            } else {
                emit(&mut t, fault, i)?;
                if body.next().is_none_or(|wait| wait.raw[0] != 0xbf8c_0000) {
                    return unsupported(i, "FAST scalar audit drain");
                }
                issued = true;
            }
        }
        if !issued {
            return Err(LowerError::Unsupported(
                "FAST scalar audit missing load".into(),
            ));
        }
        let reason = t.ld(fault);
        t.store_word(63, reason);
        for k in 0..108 {
            let value = t.sreg(k);
            t.store_word(64 + k, value);
        }
        t.m.emit_void(op::RETURN, &[]);
        t.m.emit_void(op::FUNCTION_END, &[]);
        Ok(t.finish(main, splice, false))
    }
}
