//! One checked, single-block LDS exchange for the Wave64 AOT path.
//! Job of the caller: prove operand readiness, a common barrier and LGKM
//! retirement (including no observation of an early VGPR result).

use super::fast_entry::{Hooks, Wave, lower};
use super::{EXEC_LO, Inst, LowerError, Options, Res, Tx, unsupported};
use crate::{Decode, Isa};
use relift_gpu_nv::spirv::op;

/// First DS failure in the worker's sticky bits 12..15. Each subsequent
/// effect, including a later lane of the same read, requires a healthy wave.
const MISSING_WRITER: u32 = 1 << 12;
const TWO_WRITERS: u32 = 2 << 12;
const OUT_OF_RANGE: u32 = 3 << 12;
const UNALIGNED: u32 = 4 << 12;
const WRITE_AFTER_BARRIER: u32 = 5 << 12;
const READ_BEFORE_BARRIER: u32 = 6 << 12;
const NONZERO_LANE: u32 = 7 << 12;
const SECOND_STORE: u32 = 8 << 12;
const ABSENT: u32 = u32::MAX;

/// Function variables interned above all encoded scalar operands and SCC.
/// These keys are local to this emitter, never read as guest registers.
struct Stage {
    tag: u32,
    value: u32,
    exchanged: u32,
}

impl Stage {
    fn get(t: &mut Tx) -> Self {
        Self {
            tag: t.reg_var(true, 0x1_0000),
            value: t.reg_var(true, 0x1_0001),
            exchanged: t.reg_var(true, 0x1_0002),
        }
    }
}

fn allocation(t: &Tx, wave: Wave) -> Res<u32> {
    match t.lds {
        Some((var, 128)) if t.wave64 && matches!(wave.waves, 1 | 2) => Ok(var),
        _ => Err(LowerError::Unsupported("FAST LDS allocation".into())),
    }
}

pub(super) fn init(t: &mut Tx, wave: Wave) -> Res<()> {
    allocation(t, wave)?;
    let stage = Stage::get(t);
    let absent = t.cu(ABSENT);
    t.st(stage.tag, absent);
    let zero = t.cu(0);
    t.st(stage.exchanged, zero);
    Ok(())
}

fn shared(t: &mut Tx, var: u32, index: u32) -> u32 {
    let ptr = t.m.t_ptr(4, t.u32t);
    t.m.emit(op::ACCESS_CHAIN, ptr, &[var, index])
}

/// Called unconditionally before the uniform rendezvous. The invocation
/// index is the physical worker, not a guest-supplied owner or address.
pub(super) fn publish(t: &mut Tx, wave: Wave) -> Res<()> {
    let var = allocation(t, wave)?;
    let stage = Stage::get(t);
    let index = t.opk(op::I_MUL, wave.index, 2);
    let slot = shared(t, var, index);
    let ok = wave.ok(t);
    let address = t.ld(stage.tag);
    let absent = t.cu(ABSENT);
    let tag = t.sel(ok, address, absent);
    t.st(slot, tag);
    let present = t.testk(op::I_NOT_EQUAL, tag, ABSENT);
    t.when(present, |t| {
        let payload = t.opk(op::I_ADD, index, 1);
        let dst = shared(t, var, payload);
        let value = t.ld(stage.value);
        t.st(dst, value);
        Ok(())
    })
}

fn tag(t: &mut Tx, var: u32, owner: u32) -> u32 {
    let index = t.cu(2 * owner);
    let src = shared(t, var, index);
    t.ld(src)
}

/// Both tags are immutable after the rendezvous. Check collisions even
/// when the conflicting word will never be read.
pub(super) fn exchange(t: &mut Tx, wave: Wave) -> Res<()> {
    let var = allocation(t, wave)?;
    let stage = Stage::get(t);
    let one = t.cu(1);
    t.st(stage.exchanged, one);
    if wave.waves == 2 {
        let a = tag(t, var, 0);
        let b = tag(t, var, 1);
        let present = t.testk(op::I_NOT_EQUAL, a, ABSENT);
        let same = t.test(op::I_EQUAL, a, b);
        let duplicate = t.and_b(present, same);
        wave.fail(t, duplicate, TWO_WRITERS);
    }
    Ok(())
}

fn address(t: &mut Tx, wave: Wave, base: u32, offset: u32) -> u32 {
    let byte = t.opk(op::I_ADD, base, offset);
    let wrap = t.test(op::U_LESS_THAN, byte, base);
    let past = t.testk(op::U_GREATER_THAN, byte, 508);
    let outside = t.or_b(wrap, past);
    wave.fail(t, outside, OUT_OF_RANGE);
    let low = t.opk(op::BITWISE_AND, byte, 3);
    let unaligned = t.nz(low);
    let inside = t.not_b(outside);
    let bad = t.and_b(inside, unaligned);
    wave.fail(t, bad, UNALIGNED);
    byte
}

fn write(t: &mut Tx, wave: Wave, stage: Stage, addr: u32, data: u32, offset: u32) -> Res<()> {
    let lo = t.sreg(EXEC_LO);
    let hi = t.sreg(EXEC_LO + 1);
    let higher = t.opk(op::BITWISE_AND, lo, !1);
    let other = t.op(op::BITWISE_OR, higher, hi);
    let invalid = t.nz(other);
    wave.fail(t, invalid, NONZERO_LANE);
    let active = t.testk(op::I_EQUAL, lo, 1);
    let ok = wave.ok(t);
    let issue = t.and_b(active, ok);
    t.when(issue, |t| {
        let lane = t.cu(0);
        let base = t.vreg(addr, lane);
        let byte = address(t, wave, base, offset);
        let ok = wave.ok(t);
        t.when(ok, |t| {
            let prior = t.ld(stage.tag);
            let occupied = t.testk(op::I_NOT_EQUAL, prior, ABSENT);
            let same = t.test(op::I_EQUAL, prior, byte);
            let duplicate = t.and_b(occupied, same);
            wave.fail(t, duplicate, TWO_WRITERS);
            let different = t.not_b(same);
            let second = t.and_b(occupied, different);
            wave.fail(t, second, SECOND_STORE);
            let empty = t.not_b(occupied);
            t.when(empty, |t| {
                let value = t.vreg(data, lane);
                t.st(stage.value, value);
                t.st(stage.tag, byte);
                Ok(())
            })
        })
    })
}

fn read(t: &mut Tx, wave: Wave, var: u32, addr: u32, dst: u32, offset: u32) -> Res<()> {
    let exec = t.sreg(EXEC_LO);
    t.lanes(exec, |t, lane| {
        let ok = wave.ok(t);
        t.when(ok, |t| {
            let base = t.vreg(addr, lane);
            let byte = address(t, wave, base, offset);
            let ok = wave.ok(t);
            t.when(ok, |t| {
                let first = tag(t, var, 0);
                let here = t.test(op::I_EQUAL, byte, first);
                let found = if wave.waves == 2 {
                    let second = tag(t, var, 1);
                    let there = t.test(op::I_EQUAL, byte, second);
                    t.or_b(here, there)
                } else {
                    here
                };
                let missing = t.not_b(found);
                wave.fail(t, missing, MISSING_WRITER);
                t.when(found, |t| {
                    let index = t.selk(here, 1, 3);
                    let src = shared(t, var, index);
                    let value = t.ld(src);
                    t.set_vreg(dst, lane, value);
                    Ok(())
                })
            })
        })
    })
}

pub(super) fn emit(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    let var = allocation(t, wave)?;
    let store = match i.name() {
        "DS_WRITE_B32" => true,
        "DS_READ_B32" => false,
        _ => return unsupported(i, &format!("FAST LDS operation at {k}")),
    };
    let [addr, data, extra, dst] = i.raw[1].to_le_bytes().map(u32::from);
    if i.isa != Isa::Ps5
        || i.encoding().name != "ENC_DS"
        || i.field("GDS") != Some(0)
        || i.raw[0] & 0x10000 != 0
        || extra != 0
        || (store && dst != 0)
        || (!store && data != 0)
    {
        return unsupported(i, "FAST LDS controls");
    }
    let offset = i.raw[0] & 0xffff;
    let stage = Stage::get(t);
    let phase = t.ld(stage.exchanged);
    let wrong = t.testk(op::I_EQUAL, phase, u32::from(store));
    wave.fail(
        t,
        wrong,
        if store {
            WRITE_AFTER_BARRIER
        } else {
            READ_BEFORE_BARRIER
        },
    );
    let ok = wave.ok(t);
    t.when(ok, |t| {
        if store {
            write(t, wave, stage, addr, data, offset)
        } else {
            read(t, wave, var, addr, dst, offset)
        }
    })
}

/// Observe the test destination and independent scalar work at the final
/// drain, including the entry values of lanes suppressed by the read mask.
fn audit_step(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    if i.encoding().name == "ENC_DS" {
        emit(t, wave, k, i)?;
        if !matches!(i.raw[1], 0x0000_0500 | 0x0200_0001) {
            return unsupported(i, "FAST LDS audit registers");
        }
        return Ok(());
    }
    t.salu(i)?;
    if k == 6 {
        let base = t.opk(op::I_MUL, wave.index, 65);
        let record = t.opk(op::I_ADD, base, 16);
        let shift = t.sreg(10);
        wave.store(t, record, shift);
        let full = t.cu(u32::MAX);
        t.masked_lanes(full, Some(full), |t, lane| {
            let row = t.opk(op::I_ADD, record, 1);
            let index = t.op(op::I_ADD, row, lane);
            let value = t.vreg(2, lane);
            wave.store(t, index, value);
            Ok(())
        })?;
    }
    Ok(())
}

fn audit_faults(t: &mut Tx, wave: Wave) -> Res<()> {
    let zero = t.cu(0);
    let mut faults = zero;
    for w in 0..wave.waves {
        let index = t.cu(w);
        let src =
            t.m.emit(op::ACCESS_CHAIN, t.pword, &[wave.scratch, zero, index]);
        let bits = t.ld(src);
        faults = t.op(op::BITWISE_OR, faults, bits);
    }
    let group = t.cu(12);
    wave.store(t, group, faults);
    Ok(())
}

impl Options {
    /// Emit a DS-only audit, not a translated shader. Entry EXEC controls
    /// the first instruction, s[8:9] the second. Scratch reports faults,
    /// END and the final s10 and v2 rows. No output binding is published.
    pub fn fast_lds_audit(waves: u32, before: [u32; 2], after: [u32; 2]) -> Res<Vec<u32>> {
        let words = [
            before[0],
            before[1],
            0xbf8c_0000,
            0xbf8a_0000,
            0xbefe_0408,
            after[0],
            after[1],
            0x900a_8108,
            0xbf8c_0000,
            0xbf81_0000,
        ];
        let error = || LowerError::Unsupported("FAST LDS controls".into());
        let program = Isa::Ps5.decode_all(&words).map_err(|_| error())?;
        if program.len() != 8
            || program[0].encoding().name != "ENC_DS"
            || program[4].encoding().name != "ENC_DS"
        {
            return Err(error());
        }
        let hooks = Hooks {
            init: Some(init),
            publish: Some(publish),
            exchange: Some(exchange),
            emit: Some(audit_step),
            commit: Some(audit_faults),
            ..Hooks::default()
        };
        let rows = [(0, 1), (1, u64::MAX), (2, u64::MAX), (5, 1)];
        lower(&program, waves, &[8, 9, 10, 11, 12, 13, 14], &rows, hooks)
    }
}
