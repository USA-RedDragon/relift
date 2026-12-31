//! Arithmetic for the checked FAST body. No graph, readiness or launch inference.

use super::fast_entry::{Hooks, Wave, lower};
use super::{EXEC_LO, Inst, LowerError, Options, Res, Stage, Tx, VCC_LO, op, unsupported};
use crate::lower::valu::wave_math::modified_mul;
use crate::table::flag;
use crate::{Decode, Isa};

impl Tx {
    pub(in crate::lower) fn arithmetic_fault(&mut self, fault: u32, bad: u32) {
        let flag = self.selk(bad, super::FAST_ARITHMETIC_FAULT, 0);
        let old = self.ld(fault);
        let next = self.op(op::BITWISE_OR, old, flag);
        self.st(fault, next);
    }
}

const MODE: &str = "FAST ALU requires PS5 Wave64 FLOAT_MODE c0, IEEE off, DX10_CLAMP on";

fn arithmetic(i: &Inst, joined: bool) -> Res<()> {
    let enc = i.encoding().name;
    let class = enc.strip_prefix("ENC_").unwrap_or(enc);
    let name = i.name();
    if i.isa != Isa::Ps5 || crate::ps5::unverified(name) || name.contains("_LEGACY_") {
        return unsupported(i, "unproved FAST PS5 arithmetic");
    }
    if i.op().flags & (flag::BRANCH | flag::INDIRECT | flag::TERMINATOR) != 0
        || name.starts_with("S_WAITCNT")
        || match class {
            "SOPP" => !matches!(name, "S_NOP" | "S_INST_PREFETCH"),
            _ => !class.starts_with("SOP") && !class.starts_with("VOP"),
        }
    {
        return unsupported(i, "not FAST arithmetic");
    }
    if enc.contains("DPP")
        || name.starts_with("V_MOVREL")
        || name.starts_with("V_PERMLANE")
        || matches!(name, "V_READLANE_B32" | "V_WRITELANE_B32")
            && !(joined && crate::lower::ngg::fast_lane::physical(i).is_some())
    {
        return unsupported(i, "FAST cross-lane or indexed register access");
    }
    if name == "V_READFIRSTLANE_B32" && enc.contains("SDWA") {
        return unsupported(i, "FAST SDWA first lane");
    }
    Ok(())
}

enum Payload {
    Full(u32),
    Half(u32),
}

/// Arithmetic NaN payloads are not defined by ordinary float lowering. Test
/// active results, not masks, integer data or exact bit paths. For MIXLO/HI
/// the emitter checks only the new half before the sibling merge.
fn payload_dst(i: &Inst) -> Res<Option<Payload>> {
    let name = i.name();
    if let Some(select) = crate::lower::valu::wave_half::nan_select(i) {
        return Ok(Some(Payload::Half(select)));
    }
    if !i
        .op()
        .operands
        .iter()
        .any(|o| o.output && o.format == "NUM_F32")
        || !i
            .op()
            .operands
            .iter()
            .any(|o| o.input && o.format == "NUM_F32")
        || (name.starts_with("V_MIN") || name.starts_with("V_MAX") || name.starts_with("V_MED"))
            && !crate::lower::valu::wave_output::scaled_payload(i)
        || matches!(
            name,
            "V_RCP_IFLAG_F32"
                | "V_RCP_F32"
                | "V_FRACT_F32"
                | "V_LOG_F32"
                | "V_EXP_F32"
                | "V_SIN_F32"
                | "V_COS_F32"
                | "V_RSQ_F32"
                | "V_SQRT_F32"
        )
    {
        return Ok(None);
    }
    if i.field("DST_SEL").is_some_and(|s| s != 6) {
        return unsupported(i, "FAST partial NaN payload");
    }
    match i.field("VDST") {
        Some(d) => Ok(Some(Payload::Full(d))),
        None => unsupported(i, "FAST unknown NaN payload destination"),
    }
}

/// The join sets DX10_CLAMP from the verified header, never from user data.
pub(super) fn emit(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    arithmetic(i, true)?;
    if t.stage != Stage::Compute
        || t.kat
        || !t.wave64
        || t.waves != Some(wave.waves)
        || !matches!(wave.waves, 1 | 2)
        || !t.flush
        || t.half_mode != 0xc0
        || t.ieee
        || t.dx10_clamp != Some(true)
        || t.compute_sdwa_dx10_clamp == Some(false)
    {
        return unsupported(i, &format!("{MODE} at instruction {k}"));
    }
    let ok = wave.ok(t);
    t.when(ok, |t| {
        let payload = payload_dst(i)?;
        if let Some(Payload::Half(select)) = payload {
            t.mix_stop = Some(crate::lower::valu::wave_half::MixStop {
                fault: wave.fault,
                select,
            });
        }
        if modified_mul(i) {
            t.measured_mul(i)?;
        } else {
            t.inst(i)?;
        }
        if t.mix_stop.is_some() {
            return unsupported(i, "FAST half guard not consumed");
        }
        if t.tables.contains_key("ps5-math") {
            return unsupported(
                i,
                "FAST requires graphics math ABI 3, not the compute table",
            );
        }
        if let Some(Payload::Full(dst)) = payload {
            let exec = t.sreg(EXEC_LO);
            t.lanes(exec, |t, lane| {
                let value = t.vreg(dst, lane);
                let bad = t.is_nan(value);
                t.arithmetic_fault(wave.fault, bad);
                Ok(())
            })?;
        }
        Ok(())
    })
}

impl Options {
    /// Lower authored straight-line ALU probes only. This is not a guest
    /// translation. FAST v1 inputs: s0,s1,s7..15 and full v0..7. A nonzero
    /// s7 injects a readiness failure before instruction zero. Scratch word
    /// 12 reports wave count; 16+528w holds the diagnostic register snapshot.
    pub fn fast_alu_audit(&self, words: &[u32], waves: u32) -> Res<Vec<u32>> {
        if self.stage != Stage::Compute
            || self.known_answer
            || !self.wave64
            || self.float_mode != 0xc0
            || self.ieee
            || self.dx10_clamp != Some(true)
            || self.compute_sdwa_dx10_clamp == Some(false)
        {
            return Err(LowerError::Unsupported(MODE.into()));
        }
        let mut program = Isa::Ps5
            .decode_all(words)
            .map_err(|e| LowerError::Unsupported(e.to_string()))?;
        for i in &program {
            arithmetic(i, false)?;
        }
        let tail = Isa::Ps5
            .decode_all(&[0xbf8a0000, 0xbf810000])
            .map_err(|e| LowerError::Unsupported(e.to_string()))?;
        program.extend(tail);
        let users = [0, 1, 7, 8, 9, 10, 11, 12, 13, 14, 15];
        let rows: [(u8, u64); 8] = std::array::from_fn(|r| (r as u8, u64::MAX));
        let hooks = Hooks {
            init: Some(|t, wave| {
                if t.waves != Some(wave.waves) {
                    return Err(LowerError::Unsupported(MODE.into()));
                }
                t.wave_math = Some(false);
                t.dx10_clamp = Some(true);
                t.compute_sdwa_dx10_clamp = Some(true);
                Ok(())
            }),
            emit: Some(probe),
            publish: Some(snapshot),
            commit: Some(|t, wave| {
                let at = t.cu(12);
                let count = t.cu(wave.waves);
                wave.store(t, at, count);
                Ok(())
            }),
            ..Hooks::default()
        };
        lower(&program, waves, &users, &rows, hooks)
    }
}

fn base(t: &mut Tx, wave: Wave) -> u32 {
    let offset = t.opk(op::I_MUL, wave.index, 528);
    t.opk(op::I_ADD, offset, 16)
}

fn probe(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    if k != 0 {
        return emit(t, wave, k, i);
    }
    let input = t.sreg(7);
    let inject = t.nz(input);
    wave.fail(t, inject, super::FAST_IMAGE_FAULT);
    emit(t, wave, k, i)?;
    t.when(inject, |t| {
        let at = base(t, wave);
        let s = t.sreg(0);
        wave.store(t, at, s);
        let at = t.opk(op::I_ADD, at, 1);
        let lane = t.cu(2);
        let v = t.vreg(0, lane);
        wave.store(t, at, v);
        Ok(())
    })
}

fn snapshot(t: &mut Tx, wave: Wave) -> Res<()> {
    let ok = wave.ok(t);
    t.when(ok, |t| {
        let base = base(t, wave);
        for (k, reg) in [
            0,
            8,
            9,
            10,
            11,
            12,
            13,
            14,
            15,
            VCC_LO,
            VCC_LO + 1,
            EXEC_LO,
            EXEC_LO + 1,
        ]
        .into_iter()
        .enumerate()
        {
            let at = t.opk(op::I_ADD, base, k as u32);
            let value = t.sreg(reg);
            wave.store(t, at, value);
        }
        let at = t.opk(op::I_ADD, base, 13);
        let scc = t.scc();
        wave.store(t, at, scc);
        let full = t.cu(u32::MAX);
        t.masked_lanes(full, Some(full), |t, lane| {
            let start = t.op(op::I_ADD, base, lane);
            for reg in 0..8 {
                let at = t.opk(op::I_ADD, start, 16 + 64 * reg);
                let value = t.vreg(reg, lane);
                wave.store(t, at, value);
            }
            Ok(())
        })
    })
}
