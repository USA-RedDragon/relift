//! FAST entry v2/v4: look up an entire read in a packed, host-retained snapshot.

pub(super) use super::fast_scalar::{
    ALIGN, DENIED, Descriptor, POLICY, WRAP, descriptor, guard, reject,
};
use super::{LowerError, Options, Res, Tx, op};

pub(super) const MAX_SLOTS: u32 = 64;
pub(super) const WIDTH: u32 = 5;
const LIMIT: u64 = 1 << 48;
const GRANT: u32 = 7;

/// Run once per worker after entry, before any guest effect. The module key
/// fixes capacity. Both SSBOs must stay immutable through completion.
pub(super) fn init(t: &mut Tx, fault: u32, capacity: u32, version: u32) -> Res<()> {
    if !(1..=MAX_SLOTS).contains(&capacity) {
        return Err(LowerError::Unsupported("FAST range capacity".into()));
    }
    if t.kat || t.live_view || t.guarded || t.image_target {
        return Err(LowerError::Unsupported("FAST range bindings".into()));
    }
    let words = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[t.buf, 0]);
    let short = t.testk(
        op::U_LESS_THAN,
        words,
        super::fast_entry::EntryLayout::PREFIX + capacity * WIDTH,
    );
    reject(t, fault, short, DENIED);
    guard(t, fault, |t| {
        validate(t, fault, capacity, words, version);
        Ok(())
    })
}

fn validate(t: &mut Tx, fault: u32, capacity: u32, words: u32, version: u32) {
    let start = t.opk(op::I_SUB, words, capacity * WIDTH);
    let total = t.load_word(43);
    let mut invalid = t.test(op::I_NOT_EQUAL, total, words);
    let trailer = t.load_word(36);
    let wrong = t.test(op::I_NOT_EQUAL, trailer, start);
    invalid = t.or_b(invalid, wrong);
    for (word, expected) in [(35, capacity), (37, 0), (42, version)] {
        let value = t.load_word(word);
        let wrong = t.testk(op::I_NOT_EQUAL, value, expected);
        invalid = t.or_b(invalid, wrong);
    }
    let count = t.load_word(34);
    let empty = t.testk(op::I_EQUAL, count, 0);
    invalid = t.or_b(invalid, empty);
    let excess = t.testk(op::U_GREATER_THAN, count, capacity);
    invalid = t.or_b(invalid, excess);
    let mut previous = t.cu64(0);
    let mut packed = t.cu64(0);
    let mut wrap = t.m.c_bool(false);
    let limit = t.cu64(LIMIT);
    for slot in 0..capacity {
        let [lo, hi, bytes, flags, offset] = std::array::from_fn(|field| {
            let at = t.opk(op::I_ADD, start, slot * WIDTH + field as u32);
            t.load_at(at)
        });
        let active = t.testk(op::U_GREATER_THAN, count, slot);
        let base = t.pair(lo, hi);
        let length = t.zext(bytes);
        let finish = t.op64(op::I_ADD, base, length);
        let past = t.test(op::U_GREATER_THAN, finish, limit);
        let past = t.and_b(active, past);
        wrap = t.or_b(wrap, past);
        let overlap = t.test(op::U_LESS_THAN, base, previous);
        let empty = t.testk(op::I_EQUAL, bytes, 0);
        let mut malformed = t.or_b(overlap, empty);
        let grant = t.testk(op::I_NOT_EQUAL, flags, GRANT);
        malformed = t.or_b(malformed, grant);
        let copy = t.zext(offset);
        let hole = t.test(op::I_NOT_EQUAL, copy, packed);
        malformed = t.or_b(malformed, hole);
        let bits = t.op(op::BITWISE_OR, lo, bytes);
        let low = t.opk(op::BITWISE_AND, bits, 3);
        let unaligned = t.nz(low);
        malformed = t.or_b(malformed, unaligned);
        let used = t.and_b(active, malformed);
        invalid = t.or_b(invalid, used);
        let mut any = bits;
        for field in [hi, flags, offset] {
            any = t.op(op::BITWISE_OR, any, field);
        }
        let dirty = t.nz(any);
        let inactive = t.not_b(active);
        let unused = t.and_b(inactive, dirty);
        invalid = t.or_b(invalid, unused);
        previous = finish;
        packed = t.op64(op::I_ADD, packed, length);
    }
    reject(t, fault, wrap, WRAP);
    let actual = t.window_words();
    let actual = t.zext(actual);
    let actual = t.opk64(op::SHIFT_LEFT_LOGICAL, actual, 2);
    let mismatch = t.test(op::I_NOT_EQUAL, actual, packed);
    let excess = t.testk64(op::U_GREATER_THAN, packed, 0xffff_fffc);
    let malformed = t.or_b(mismatch, excess);
    invalid = t.or_b(invalid, malformed);
    reject(t, fault, invalid, DENIED);
}

fn record(t: &mut Tx, start: u32, slot: u32) -> (u32, u32) {
    let offset = t.opk(op::I_MUL, slot, WIDTH);
    let at = t.op(op::I_ADD, start, offset);
    let lo = t.load_at(at);
    let high = t.opk(op::I_ADD, at, 1);
    let hi = t.load_at(high);
    (at, t.pair(lo, hi))
}

/// Only call in a healthy worker after init. Find the last base not above
/// address by binary lifting. Clamp every probe before touching the table.
/// Preflight every span before using indices in guarded, demanded fetches.
pub(super) fn check(t: &mut Tx, fault: u32, address: u32, size: u32, fetch: u32) -> u32 {
    let combined = t.op64(op::BITWISE_OR, address, size);
    let low = t.opk64(op::BITWISE_AND, combined, 3);
    let misaligned = t.nz64(low);
    let bad = t.and_b(fetch, misaligned);
    reject(t, fault, bad, ALIGN);
    let limit = t.cu64(LIMIT);
    let room = t.op64(op::I_SUB, limit, size);
    let large = t.test(op::U_GREATER_THAN, size, limit);
    let outside = t.test(op::U_GREATER_THAN, address, room);
    let wrap = t.or_b(large, outside);
    let end = t.op64(op::I_ADD, address, size);
    let bad = t.and_b(fetch, wrap);
    reject(t, fault, bad, WRAP);
    let count = t.load_word(34);
    let start = t.load_word(36);
    let mut slot = t.cu(0);
    for bit in (0..MAX_SLOTS.ilog2()).rev() {
        let next = t.opk(op::I_ADD, slot, 1 << bit);
        let active = t.test(op::U_LESS_THAN, next, count);
        let probe = t.sel(active, next, slot);
        let base = record(t, start, probe).1;
        let reached = t.test(op::U_GREATER_THAN_EQUAL, address, base);
        slot = t.sel(reached, probe, slot);
    }
    let (at, base) = record(t, start, slot);
    let length = t.opk(op::I_ADD, at, 2);
    let bytes = t.load_at(length);
    let bytes = t.zext(bytes);
    let finish = t.op64(op::I_ADD, base, bytes);
    let before = t.test(op::U_LESS_THAN, address, base);
    let past = t.test(op::U_GREATER_THAN, end, finish);
    let denied = t.or_b(before, past);
    let empty = t.testk64(op::I_EQUAL, size, 0);
    let denied = t.or_b(denied, empty);
    let bad = t.and_b(fetch, denied);
    reject(t, fault, bad, DENIED);
    let offset = t.opk(op::I_ADD, at, 4);
    let copy = t.load_at(offset);
    let delta = t.op64(op::I_SUB, address, base);
    let delta = t.lo(delta);
    let position = t.op(op::I_ADD, copy, delta);
    t.opk(op::SHIFT_RIGHT_LOGICAL, position, 2)
}

struct Read {
    index: u32,
    fetch: u32,
    double: u32,
}

fn preflight(t: &mut Tx, fault: u32, d: Descriptor) -> Read {
    let stride = t.nz(d.stride);
    let policy = t.testk(op::I_NOT_EQUAL, d.policy, 0x3000_0000);
    let bad = t.or_b(stride, policy);
    let single = t.testk(op::I_EQUAL, d.records, 4);
    let double = t.testk(op::I_EQUAL, d.records, 8);
    let valid = t.or_b(single, double);
    let invalid = t.not_b(valid);
    let fetch = t.nz(d.records);
    let invalid = t.and_b(fetch, invalid);
    let bad = t.or_b(bad, invalid);
    reject(t, fault, bad, POLICY);
    let index = check(t, fault, d.base, d.bytes, fetch);
    Read {
        index,
        fetch,
        double,
    }
}

fn audit(t: &mut Tx, fault: u32, requests: [Read; 2]) -> Res<()> {
    guard(t, fault, |t| {
        for (read, dst) in requests.into_iter().zip([1, 12]) {
            for (k, demand) in [(0, read.fetch), (1, read.double)] {
                t.when(demand, |t| {
                    let word = t.opk(op::I_ADD, read.index, k);
                    let ptr = t.window_ptr(word);
                    let value = t.m.emit(op::LOAD, t.u32t, &[ptr]);
                    let count = t.load_word(3);
                    let next = t.opk(op::I_ADD, count, 1);
                    t.store_word(3, next);
                    t.store_word(dst + k, value);
                    Ok(())
                })?;
            }
        }
        Ok(())
    })
}

impl Options {
    /// Standalone one-worker range audit, not a guest launch. Supply at least
    /// 48 words at binding 0 with linear byte descriptors in words 4..8 and
    /// 8..12 (zero, four or eight bytes) and the v2 trailer after the prefix.
    /// Word zero receives the fault; results begin at words one and twelve.
    /// Zero word three on input; it counts executed payload loads.
    pub fn fast_ranges_audit(capacity: u32) -> Res<Vec<u32>> {
        let mut options = Self::compute_wave(0, [64, 1, 1], 0, 0);
        options.wave64 = true;
        let mut t = Tx::buffers(&options, super::MEMORY_BINDING, true);
        let void = t.m.t_void();
        let ty = t.m.t_fn(void);
        let main = t.m.id();
        let entry = t.m.id();
        t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
        t.m.emit_void(op::LABEL, &[entry]);
        let splice = t.m.body.len();
        let fault = t.var(0);
        init(&mut t, fault, capacity, 2)?;
        guard(&mut t, fault, |t| {
            let requests = [4, 8].map(|start| {
                let words = std::array::from_fn(|k| t.load_word(start + k as u32));
                let d = descriptor(t, fault, words);
                preflight(t, fault, d)
            });
            audit(t, fault, requests)
        })?;
        let reason = t.ld(fault);
        t.store_word(0, reason);
        t.m.emit_void(op::RETURN, &[]);
        t.m.emit_void(op::FUNCTION_END, &[]);
        Ok(t.finish(main, splice, false))
    }
}
