//! One FAST group, one leader. No guest program is selected by this leaf.

use super::fast_entry::{Hooks, Wave, lower, storage};
use super::fast_links::Links;
use super::{Inst, LowerError, Options, Res, Tx, inst, op, str_words};
use crate::{Decode, Isa};
use relift_gpu_nv::spirv::Module;

const SLOTS: u32 = 128;
const HEADER: u32 = 16;
const STRIDE: u32 = 5;
const INDEX: u32 = 512;
const DRAW: u32 = 896;

const SHORT: u32 = 1;
const WORKER: u32 = 2;
const NO_END: u32 = 4;
const SENDER: u32 = 8;
const COUNTS: u32 = 16;
const COVERAGE: u32 = 32;
const FLAGS: u32 = 64;
const BAD_INDEX: u32 = 128;
const POS1: u32 = 256;
const PARAM: u32 = 512;

struct Layout {
    version: u32,
    prim: u32,
    pos0: u32,
    pos1: u32,
    params: std::ops::RangeInclusive<u32>,
    vertex_words: u32,
}

const V1: Layout = Layout {
    version: 1,
    prim: 0,
    pos0: 1,
    pos1: 2,
    params: 3..=11,
    vertex_words: 4,
};

pub(super) fn load(t: &mut Tx, wave: Wave, base: u32, offset: u32) -> u32 {
    let zero = t.cu(0);
    let index = t.opk(op::I_ADD, base, offset);
    let ptr =
        t.m.emit(op::ACCESS_CHAIN, t.pword, &[wave.scratch, zero, index]);
    t.ld(ptr)
}

pub(super) fn store(t: &mut Tx, output: u32, index: u32, value: u32) {
    let zero = t.cu(0);
    let ptr = t.m.emit(op::ACCESS_CHAIN, t.pword, &[output, zero, index]);
    t.st(ptr, value);
}

pub(super) fn reject(t: &mut Tx, faults: u32, bad: u32, reason: u32) {
    let bits = t.selk(bad, reason, 0);
    let prior = t.ld(faults);
    let next = t.op(op::BITWISE_OR, prior, bits);
    t.st(faults, next);
}

pub(super) fn each(t: &mut Tx, count: u32, body: impl FnOnce(&mut Tx, u32)) {
    let cursor = t.var(0);
    let header = t.m.id();
    let run = t.m.id();
    let advance = t.m.id();
    let done = t.m.id();
    t.m.emit_void(op::BRANCH, &[header]);
    t.m.emit_void(op::LABEL, &[header]);
    let slot = t.ld(cursor);
    let live = t.test(op::U_LESS_THAN, slot, count);
    t.m.emit_void(op::LOOP_MERGE, &[done, advance, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[live, run, done]);
    t.m.emit_void(op::LABEL, &[run]);
    body(t, slot);
    t.m.emit_void(op::BRANCH, &[advance]);
    t.m.emit_void(op::LABEL, &[advance]);
    let next = t.opk(op::I_ADD, slot, 1);
    t.st(cursor, next);
    t.m.emit_void(op::BRANCH, &[header]);
    t.m.emit_void(op::LABEL, &[done]);
}

#[derive(Clone, Copy)]
struct Counts {
    vertices: u32,
    triangles: u32,
}

fn workers(t: &mut Tx, wave: Wave, faults: u32) -> Counts {
    let zero = t.cu(0);
    let mut senders = zero;
    let mut vertices = zero;
    let mut triangles = zero;
    for worker in 0..wave.waves {
        let base = t.cu(worker);
        let fault = load(t, wave, base, 0);
        let failed = t.nz(fault);
        reject(t, faults, failed, WORKER);
        let end = load(t, wave, base, 2);
        let missing = t.testk(op::I_NOT_EQUAL, end, 1);
        reject(t, faults, missing, NO_END);
        let sent = load(t, wave, base, 4);
        let invalid = t.testk(op::U_GREATER_THAN, sent, 1);
        reject(t, faults, invalid, SENDER);
        senders = t.op(op::I_ADD, senders, sent);
        let v = load(t, wave, base, 6);
        let p = load(t, wave, base, 8);
        let both = t.op(op::BITWISE_OR, v, p);
        let active = t.testk(op::I_EQUAL, sent, 1);
        let stray = t.sel(active, zero, both);
        let unsent = t.nz(stray);
        reject(t, faults, unsent, COUNTS);
        vertices = t.sel(active, v, vertices);
        triangles = t.sel(active, p, triangles);
    }
    let bad = t.testk(op::I_NOT_EQUAL, senders, 1);
    reject(t, faults, bad, SENDER);
    let has_v = t.nz(vertices);
    let has_p = t.nz(triangles);
    let uneven = t.test(op::LOGICAL_NOT_EQUAL, has_v, has_p);
    reject(t, faults, uneven, COUNTS);
    for count in [vertices, triangles] {
        let large = t.testk(op::U_GREATER_THAN, count, 64 * wave.waves);
        reject(t, faults, large, COUNTS);
    }
    if wave.slot_key != super::fast_body::SlotKey::default() {
        for pair in [wave.slot_key.declared, wave.slot_key.reserved] {
            for (count, limit) in [vertices, triangles].into_iter().zip(pair) {
                let excess = t.testk(op::U_GREATER_THAN, count, limit);
                reject(t, faults, excess, COUNTS);
            }
        }
    }
    Counts {
        vertices,
        triangles,
    }
}

pub(super) fn plane(id: u32) -> u32 {
    HEADER + id * STRIDE * SLOTS
}

fn indices(t: &mut Tx, packed: u32) -> [u32; 3] {
    [0, 10, 20].map(|shift| {
        let shifted = t.opk(op::SHIFT_RIGHT_LOGICAL, packed, shift);
        t.opk(op::BITWISE_AND, shifted, 1023)
    })
}

/// Each slot has a single physical writer. A second export by the same
/// writer must already have set its sticky fault before rendezvous.
fn check_slots(t: &mut Tx, wave: Wave, faults: u32, counts: Counts, links: Option<&Links>) {
    let limit = t.cu(SLOTS);
    each(t, limit, |t, slot| {
        let base = t.opk(op::I_MUL, slot, STRIDE);
        let vertex = t.test(op::U_LESS_THAN, slot, counts.vertices);
        let prim = t.test(op::U_LESS_THAN, slot, counts.triangles);
        for (id, live, mask) in [(V1.prim, prim, 1), (V1.pos0, vertex, 15)] {
            let en = load(t, wave, base, plane(id));
            let required = t.selk(live, mask, 0);
            let wrong = t.test(op::I_NOT_EQUAL, en, required);
            reject(t, faults, wrong, COVERAGE);
        }
        if let Some(layout) = links {
            layout.check(t, wave, faults, base, vertex);
        } else {
            let extra = load(t, wave, base, plane(V1.pos1));
            let pos1 = t.nz(extra);
            reject(t, faults, pos1, POS1);
            let mut params = t.cu(0);
            for id in V1.params {
                let en = load(t, wave, base, plane(id));
                params = t.op(op::BITWISE_OR, params, en);
            }
            let param = t.nz(params);
            reject(t, faults, param, PARAM);
        }
        t.guarded(prim, |t| {
            let packed = load(t, wave, base, plane(V1.prim) + 1);
            let flags = t.testk(op::U_GREATER_THAN_EQUAL, packed, 1 << 30);
            reject(t, faults, flags, FLAGS);
            for index in indices(t, packed) {
                let bad = t.test(op::U_GREATER_THAN_EQUAL, index, counts.vertices);
                reject(t, faults, bad, BAD_INDEX);
            }
        });
    });
}

fn release(t: &mut Tx) {
    let workgroup = t.cu(2);
    let uniform_release = t.cu(0x44);
    t.m.emit_void(op::MEMORY_BARRIER, &[workgroup, uniform_release]);
}

fn publish(t: &mut Tx, wave: Wave, output: u32, counts: Counts, links: Option<&Links>) {
    each(t, counts.vertices, |t, slot| {
        let base = t.opk(op::I_MUL, slot, STRIDE);
        let dest = t.opk(op::I_MUL, slot, V1.vertex_words);
        if let Some(layout) = links {
            layout.copy(t, wave, output, base, dest);
        }
        for k in 0..V1.vertex_words {
            let component = load(t, wave, base, plane(V1.pos0) + 1 + k);
            let index = t.opk(op::I_ADD, dest, k);
            store(t, output, index, component);
        }
    });
    each(t, counts.triangles, |t, slot| {
        let base = t.opk(op::I_MUL, slot, STRIDE);
        let packed = load(t, wave, base, plane(V1.prim) + 1);
        let dest = t.opk(op::I_MUL, slot, 3);
        for (k, value) in indices(t, packed).into_iter().enumerate() {
            let index = t.opk(op::I_ADD, dest, INDEX + k as u32);
            store(t, output, index, value);
        }
    });
    for k in 1..5 {
        let index = t.cu(DRAW + k);
        let value = t.cu(u32::from(k == 1));
        store(t, output, index, value);
    }
    release(t);
    let draw = t.cu(DRAW);
    let count = t.opk(op::I_MUL, counts.triangles, 3);
    store(t, output, draw, count);
}

/// Called exactly once by the leader after fast_entry's final workgroup
/// barrier. Binding 3 must have room for the diagnostic header.
pub(super) fn commit(t: &mut Tx, wave: Wave) -> Res<()> {
    transaction(t, wave, None)
}

pub(super) fn transaction(t: &mut Tx, wave: Wave, links: Option<&Links>) -> Res<()> {
    if !(1..=2).contains(&wave.waves) {
        return Err(LowerError::Unsupported("FAST commit wave count".into()));
    }
    let output = storage(t, 2);
    let faults = t.var(0);
    let scratch = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[wave.scratch, 0]);
    let words = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[output, 0]);
    let base = links.map_or(DRAW + 5, Links::words);
    let required = base + wave.log.map_or(0, super::fast_store::Log::words);
    let short = t.testk(op::U_LESS_THAN, words, required);
    reject(t, faults, short, SHORT);
    let minimum = links.map_or(plane(*V1.params.end() + 1), Links::scratch_words);
    let minimum = wave.log.map_or(minimum, |log| log.scratch(wave.waves));
    let missing = t.testk(op::U_LESS_THAN, scratch, minimum);
    reject(t, faults, missing, SHORT);
    let ready = t.not_b(missing);
    t.guarded(ready, |t| {
        let counts = workers(t, wave, faults);
        check_slots(t, wave, faults, counts, links);
        if let Some(log) = wave.log {
            log.validate(t, wave, faults);
        }
        let reason = t.ld(faults);
        let valid = t.testk(op::I_EQUAL, reason, 0);
        t.guarded(valid, |t| {
            if let Some(layout) = links {
                layout.header(t, output);
            }
            if let Some(log) = wave.log {
                log.publish(t, wave, output, base);
            }
            publish(t, wave, output, counts, links);
        });
    });
    let reason = t.ld(faults);
    let fault_word = t.cu(10);
    wave.store(t, fault_word, reason);
    release(t);
    let failed = t.nz(reason);
    let status = t.selk(failed, 2, 1);
    let status_word = t.cu(11);
    wave.store(t, status_word, status);
    Ok(())
}

/// Audit-only NOP sites stand for a successful sender and a possible late
/// worker fault. The caller supplies physical planes, never a guest program.
pub(super) fn audit_site(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    if i.name() != "S_NOP" || !matches!(k, 0 | 2) {
        return Err(LowerError::Unsupported("FAST commit audit site".into()));
    }
    if k == 0 {
        for (offset, reg) in [(4, 8), (6, 9), (8, 10)] {
            let index = t.opk(op::I_ADD, wave.index, offset);
            let value = t.sreg(reg);
            wave.store(t, index, value);
        }
    } else {
        let duplicate = t.sreg(11);
        let bad = t.nz(duplicate);
        wave.fail(t, bad, 1 << 24);
    }
    Ok(())
}

pub(super) fn version_check(version: u32, expected: u32) -> Res<()> {
    if version != expected {
        return Err(LowerError::Unsupported("FAST publication version".into()));
    }
    Ok(())
}

impl Options {
    /// Authored barrier and commit exercise only. Scratch is seeded with
    /// physical slots. User s8..s11 hold sent, counts and late fault input.
    pub fn fast_commit_audit(waves: u32) -> Res<Vec<u32>> {
        let p = Isa::Ps5
            .decode_all(&[0xbf800000, 0xbf8a0000, 0xbf800000, 0xbf810000])
            .map_err(|e| LowerError::Unsupported(e.to_string()))?;
        let hooks = Hooks {
            emit: Some(audit_site),
            commit: Some(commit),
            ..Hooks::default()
        };
        lower(&p, waves, &[8, 9, 10, 11, 12, 13, 14], &[(5, 1)], hooks)
    }

    /// Read exactly the positions written by one successful v1 commit.
    /// Use its uint32 index list, zero vertex offset and indexed arguments.
    pub fn fast_commit_reader(version: u32, pos1: bool, params: u32) -> Res<Vec<u32>> {
        version_check(version, V1.version)?;
        if pos1 {
            return Err(LowerError::Unsupported("FAST POS1 reader".into()));
        }
        if params != 0 {
            return Err(LowerError::Unsupported("FAST PARAM reader".into()));
        }
        Ok(reader())
    }
}

fn reader() -> Vec<u32> {
    let mut m = Module::new();
    let u = m.t_u32();
    let i = m.t_i32();
    let f = m.t_f32();
    let vec4 = m.t_vec(f, V1.vertex_words);
    let array = m.t_runtime_array(u);
    m.deco(array, 6, &[4]);
    let block = m.t_struct_unique(&[array]);
    m.deco(block, 2, &[]);
    m.member_deco(block, 0, 35, &[0]);
    let storage = m.t_ptr(12, block);
    let output = m.global(storage, 12);
    m.deco(output, 34, &[0]);
    m.deco(output, 33, &[2]);
    m.deco(output, 24, &[]);
    let input = m.t_ptr(1, i);
    let vertex = m.global(input, 1);
    m.deco(vertex, 11, &[42]);
    let out = m.t_ptr(3, vec4);
    let position = m.global(out, 3);
    m.deco(position, 11, &[0]);
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![0, main];
    entry.extend(str_words("main"));
    entry.extend([vertex, position, output]);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    let id = m.emit(op::LOAD, i, &[vertex]);
    let index = m.bitcast(u, id);
    let stride = m.c_u32(V1.vertex_words);
    let base = m.emit(op::I_MUL, u, &[index, stride]);
    let word = m.t_ptr(12, u);
    let zero = m.c_u32(0);
    let parts = [0, 1, 2, 3].map(|offset| {
        let k = m.c_u32(offset);
        let at = m.emit(op::I_ADD, u, &[base, k]);
        let ptr = m.emit(op::ACCESS_CHAIN, word, &[output, zero, at]);
        let bits = m.emit(op::LOAD, u, &[ptr]);
        m.bitcast(f, bits)
    });
    let pos = m.emit(op::COMPOSITE_CONSTRUCT, vec4, &parts);
    m.emit_void(op::STORE, &[position, pos]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}
