use super::tx::{EXEC_LO, NULL, VCC_LO};
use crate::Inst;

mod curve;
mod derivatives;
pub use derivatives::prove_pixel_derivatives;

/// AMD RDNA 2 ISA, Vector Condition Code and Table 61: a comparison
/// overwrites D[n] with EXEC[n] & predicate[n]. For F the result is zero
/// even for inactive lanes, independent of the wave's shape or ordering.
/// Return the first scalar destination word, including explicit SDWA SDST.
pub fn ps5_zero_ballot(i: &Inst) -> Option<u32> {
    if i.isa != crate::Isa::Ps5 {
        return None;
    }
    if matches!(
        i.name(),
        "V_CMPX_F_F16"
            | "V_CMPX_F_F32"
            | "V_CMPX_F_F64"
            | "V_CMPX_F_I32"
            | "V_CMPX_F_U32"
            | "V_CMPX_F_I64"
            | "V_CMPX_F_U64"
    ) {
        return Some(EXEC_LO);
    }
    if !matches!(
        i.name(),
        "V_CMP_F_F16"
            | "V_CMP_F_F32"
            | "V_CMP_F_F64"
            | "V_CMP_F_I32"
            | "V_CMP_F_U32"
            | "V_CMP_F_I64"
            | "V_CMP_F_U64"
    ) {
        return None;
    }
    match i.encoding().name {
        "ENC_VOP3" | "VOP3_INST_LITERAL" => i.field("VDST"),
        "VOPC_VOP_SDWA_SDST_ENC" if i.field("SD") == Some(1) => i.field("SDST"),
        "ENC_VOPC" | "VOPC_INST_LITERAL" | "VOPC_VOP_SDWA_SDST_ENC" => Some(VCC_LO),
        _ => None,
    }
}

/// Whether replacing the resident wave by its current vertex at bit zero
/// preserves all observed values. The caller must still validate the vertex
/// ABI, read-only resources, exports and instruction support. A negative
/// answer requires the packed path, not necessarily a different result.
pub fn vertex_lane_local(p: &[Inst], wave64: bool) -> bool {
    prove(p, wave64, false).is_some()
}

/// Each fact must hold for every reaching definition. A splat satisfies both:
/// the scalar word agrees and bit zero represents any guest lane. Mask facts
/// for wave64 refer to aligned pairs; only a proven uniform high word may be read.
#[derive(Clone, Copy, PartialEq, Eq)]
struct State {
    uniform: u128,
    masks: u128,
    scc: bool,
    wide: bool,
}

pub(super) fn depth_snapshot(
    body: &[Inst],
    wide: bool,
    retire: bool,
    measured_depth: bool,
) -> Option<()> {
    let mut state = State {
        uniform: (1 << VCC_LO) - 1,
        masks: 1 << EXEC_LO,
        scc: false,
        wide,
    };
    for (index, i) in body.iter().enumerate() {
        match i.encoding().name {
            _ if wide
                && measured_depth
                && let Some(d) = super::valu::depth_gt_zero(i) =>
            {
                state.read(i, d, false)?.uniform.then_some(())?;
                state.write(d, true, MASK)?;
            }
            _ if retire && index + 1 == body.len() && super::valu::depth_lt_alias(i) => {
                state
                    .read(i, i.field("SRC0")?, false)?
                    .uniform
                    .then_some(())?;
                state.uniform &= !(3 << VCC_LO);
                state.write(VCC_LO, wide, MASK)?;
            }
            _ if retire
                && matches!(i.name(), "S_ADD_I32" | "S_AND_B32")
                && matches!(i.field("SDST"), Some(106 | 107)) =>
            {
                for field in ["SSRC0", "SSRC1"] {
                    state
                        .read(i, i.field(field)?, false)?
                        .uniform
                        .then_some(())?;
                }
                state.uniform |= 1 << i.field("SDST")?;
                state.masks &= !(1 << VCC_LO);
                state.scc = true;
            }
            "ENC_VINTRP" => (),
            _ if super::quad_broadcast_lane(i).is_some() => (),
            "ENC_SMEM" => {
                let (dst, n) = super::tx::Tx::pixel_snapshot_span(i).ok()?;
                let span = ((1u128 << n) - 1) << dst;
                state.uniform |= span;
                state.masks &= !(span | span >> 1);
            }
            "VOP2_VOP_SDWA"
                if matches!(
                    i.name(),
                    "V_MUL_F32" | "V_ADD_F32" | "V_MAX_F32" | "V_CNDMASK_B32"
                ) =>
            {
                if i.name() == "V_CNDMASK_B32" {
                    state.read(i, VCC_LO, wide)?.mask.then_some(())?;
                }
                let [w, z, ..] = i.raw;
                for (reg, scalar) in [(z & 255, z >> 23 & 1), (w >> 9 & 255, z >> 31)] {
                    if scalar != 0 {
                        state.read(i, reg, false)?.uniform.then_some(())?;
                    }
                }
            }
            _ => state.step(i)?,
        }
    }
    Some(())
}

fn scalar_registers(reg: u32, words: u32) -> u128 {
    let end = reg.saturating_add(words).min(128);
    (reg..end).fold(0, |bits, n| if n == NULL { bits } else { bits | 1 << n })
}

pub(super) fn compare_destination(i: &Inst) -> Option<u32> {
    if i.name().starts_with("V_CMPX_") {
        Some(EXEC_LO)
    } else if !i.name().starts_with("V_CMP_") {
        None
    } else if i.encoding().name.contains("VOP3") {
        i.field("VDST")
    } else if i.encoding().name.contains("SDWA") && i.field("SD") == Some(1) {
        i.field("SDST")
    } else {
        Some(VCC_LO)
    }
}

fn reads_mask(i: &Inst, mask: u128, scc: bool) -> bool {
    let enc = i.encoding().name;
    let sdwa = enc.contains("SDWA");
    let dpp = enc.contains("DPP");
    let mut bits = 0;
    for operand in i
        .op()
        .operands
        .iter()
        .filter(|o| o.input && o.format != "NUM_M64")
    {
        let Some(field) = operand.field else { continue };
        let Some(reg) = i.field(field) else { continue };
        let words = u32::from(operand.bits).div_ceil(32).max(1);
        let source = match field {
            "SSRC0" | "SSRC1" | "SSRC2" | "SOFFSET" => true,
            "SRC0" | "SRC1" | "SRC2" => !sdwa && !dpp,
            "VSRC0" => sdwa && i.field("S0") == Some(1),
            "VSRC1" => sdwa && i.field("S1") == Some(1),
            _ => false,
        };
        if source && scalar_source(reg, words, mask, scc) {
            return true;
        }
        bits |= match field {
            "SADDR" => scalar_registers(reg, 2),
            "SBASE" => scalar_registers(reg * 2, 2),
            "SRSRC" => scalar_registers(reg * 4, words.max(4)),
            "SSAMP" => scalar_registers(reg * 4, 4),
            "SDST" if enc.contains("SOP") => scalar_registers(reg, words),
            _ => 0,
        };
    }
    bits & mask != 0
}

fn scalar_source(reg: u32, words: u32, mask: u128, scc: bool) -> bool {
    let bits = match reg {
        253 => return scc,
        251 => scalar_registers(VCC_LO, 1),
        252 => scalar_registers(EXEC_LO, 1),
        _ => scalar_registers(reg, words),
    };
    bits & mask != 0
}

fn waited_vcc_load(prefix: &[Inst]) -> bool {
    for i in prefix.iter().rev() {
        match i.name() {
            "S_BUFFER_LOAD_DWORD" => return i.field("SDATA") == Some(VCC_LO),
            "S_NOP" | "S_WAITCNT" => (),
            name if name.starts_with("V_")
                && !name.starts_with("V_CMP")
                && !name.contains("_CO_")
                && i.op()
                    .operands
                    .iter()
                    .filter(|o| o.output)
                    .all(|o| matches!(o.kind, crate::table::Kind::Vgpr)) => {}
            _ => return false,
        }
    }
    false
}

pub(super) fn observes_compare_mask(p: &[Inst], mixed: bool) -> bool {
    let straight = mixed && !p.iter().any(|i| crate::cfg::is_branch(i.name()));
    let mut offsets = vec![0];
    for i in p {
        offsets.push(offsets.last().copied().unwrap_or_default() + i.words());
    }
    let mut reach = vec![None; p.len() + 1];
    let mut work = vec![0usize];
    reach[0] = Some((0u128, false));
    while let Some(k) = work.pop() {
        let Some(i) = p.get(k) else { continue };
        let Some((mut mask, mut scc)) = reach[k] else {
            continue;
        };
        let name = i.name();
        let enc = i.encoding().name;
        let scalar = enc.contains("SOP1")
            || enc.contains("SOP2")
            || enc.contains("SOPC")
            || enc.contains("SOPK");
        let conditional = name.starts_with("S_CMOV");
        let exec_op = name.contains("SAVEEXEC") || name.contains("WREXEC");
        let exec = scalar_registers(EXEC_LO, 1);
        let old_exec = mask & exec != 0;
        let mut tainted = reads_mask(i, mask, scc)
            || exec_op && old_exec
            || scc
                && (conditional
                    || name.starts_with("S_CSELECT_")
                    || name.starts_with("S_ADDC_")
                    || name.starts_with("S_SUBB_"));
        if !scalar && tainted {
            return true;
        }
        if match name {
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => mask & (1 << VCC_LO) != 0,
            "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" => mask & (1 << EXEC_LO) != 0,
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => scc,
            _ => false,
        } {
            return true;
        }
        if straight && name == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0 && waited_vcc_load(&p[..k]) {
            mask &= !(1 << VCC_LO);
        }
        if let Some(dst) = ps5_zero_ballot(i) {
            mask &= !scalar_registers(dst, 1);
        } else if let Some(dst) = compare_destination(i) {
            mask |= scalar_registers(dst, 1);
        } else if scalar {
            if let Some(dst) = i.field("SDST") {
                let words = i
                    .op()
                    .operands
                    .iter()
                    .find(|o| o.output && o.field == Some("SDST"))
                    .map_or(1, |o| u32::from(o.bits).div_ceil(32).max(1));
                let written = scalar_registers(dst, words);
                if conditional
                    || name.starts_with("S_BITSET")
                    || name.starts_with("S_CMPK_")
                    || matches!(name, "S_ADDK_I32" | "S_MULK_I32")
                {
                    tainted |= mask & written != 0;
                }
                if matches!(name, "S_MOV_B32" | "S_MOV_B64") {
                    let src = i.field("SSRC0").unwrap_or(128);
                    let mut copy = 0;
                    for n in 0..words {
                        if (src < 128 || n == 0) && scalar_source(src + n, 1, mask, scc) {
                            copy |= scalar_registers(dst + n, 1);
                        }
                    }
                    mask = (mask & !written) | copy;
                } else if exec_op {
                    if old_exec || name.contains("WREXEC") && tainted {
                        mask |= written;
                    } else {
                        mask &= !written;
                    }
                    if tainted {
                        mask |= exec;
                    }
                } else if tainted {
                    mask |= written;
                } else if !name.starts_with("S_WAITCNT") && name != "S_VERSION" {
                    mask &= !written;
                }
            }
            if enc.contains("SOPC")
                || name.starts_with("S_CMPK_")
                || exec_op
                || name == "S_ADDK_I32"
            {
                scc = tainted;
            } else if tainted && !conditional && !name.starts_with("S_MOV_") {
                scc = true;
            }
        }
        let mut edge = |dest: usize| {
            let old = reach[dest];
            let mut joined = old.unwrap_or_default();
            joined.0 |= mask;
            joined.1 |= scc;
            if old != Some(joined) {
                reach[dest] = Some(joined);
                work.push(dest);
            }
        };
        if name == "S_ENDPGM" || name == "S_CODE_END" {
            continue;
        }
        if name == "S_BRANCH" || name.starts_with("S_CBRANCH_") {
            if let Some(to) = i
                .field("SIMM16")
                .and_then(|n| offsets[k + 1].checked_add_signed((n as i16).into()))
                .and_then(|at| offsets.binary_search(&at).ok())
            {
                edge(to);
            }
            if name == "S_BRANCH" {
                continue;
            }
        }
        edge(k + 1);
    }
    false
}

/// Check the scalar and lane-mask dependencies of a PS5 wave64 pixel curve suffix.
pub fn pixel_curve_lane_local(p: &[Inst]) -> bool {
    curve::prove(p).is_some()
}

/// CMPX can only retire lanes. A retired invocation may go straight to
/// the restore when every intervening operation is private to a live lane.
/// No scalar, memory, derivative or cross-lane effects may escape the loop.
pub fn pixel_retirement(p: &[Inst]) -> Option<(usize, usize)> {
    let end = p.iter().position(|i| i.name() == "S_CBRANCH_EXECNZ")?;
    let head = crate::cfg::Layout::new(p)?.target(end)?;
    let save = p.get(head.checked_sub(1)?)?;
    let reg = save.field("SDST")?;
    let restore = p.get(end + 1)?;
    if save.raw[0] != 0xbe80_047e | reg << 16
        || reg > 104
        || reg & 1 != 0
        || restore.raw[0] != 0xbefe_0400 | reg
        || head >= end
        || !p[end - 1].name().starts_with("V_CMPX_")
    {
        return None;
    }
    let cmp = p[end - 1].raw[0];
    let induction = cmp >> 9 & 255;
    let init = p.get(head.checked_sub(2)?)?;
    if init.name() != "V_MAX_F32"
        || init.raw[0] & 511 != 128
        || init.raw[0] >> 17 & 255 != induction
        || p[end - 1].name() != "V_CMPX_GT_F32"
        || !matches!(cmp & 511, 240 | 242 | 244 | 246)
    {
        return None;
    }
    let mut advances = false;
    for (k, i) in p.iter().enumerate() {
        if (head..end - 1).contains(&k) && i.raw[0] >> 17 & 255 == induction {
            if i.name() != "V_ADD_F32"
                || i.raw[0] >> 9 & 255 != induction
                || !matches!(i.raw[0] & 511, 240 | 242 | 244 | 246)
            {
                return None;
            }
            advances = true;
        }
        if i.isa != crate::Isa::Ps5 {
            return None;
        }
        let safe = if k + 1 == head || k == end || k == end + 1 {
            true
        } else if k + 1 == end {
            i.encoding().name == "ENC_VOPC"
                && i.name().ends_with("_F32")
                && i.raw[0] & 511 >= 240
                && i.raw[0] & 511 != 255
        } else if matches!(
            i.name(),
            "V_ADD_F32" | "V_MUL_F32" | "V_MIN_F32" | "V_MAX_F32" | "V_CVT_PKRTZ_F16_F32"
        ) {
            i.encoding().name == "ENC_VOP2"
                && matches!(i.raw[0] & 511, 128..=208 | 240..=248 | 256..=511)
        } else if k < head {
            matches!(i.name(), "V_INTERP_P1_F32" | "V_INTERP_P2_F32")
                || i.name() == "S_MOV_B32" && i.field("SDST") == Some(124)
        } else {
            k > end && matches!(i.name(), "EXP" | "S_ENDPGM")
        };
        if !safe {
            return None;
        }
    }
    advances.then_some((head, end))
}

pub(super) fn prove(p: &[Inst], wide: bool, pixel: bool) -> Option<()> {
    if pixel && pixel_retirement(p).is_some() {
        return Some(());
    }
    prove_impl(p, wide, pixel, None, None, None, false)
}

pub(super) fn prove_discard(
    p: &[Inst],
    options: &super::Options,
    null: usize,
    snapshot: bool,
    conditional: Option<&super::DiscardSnapshotGuard>,
    retirement_exit: Option<usize>,
) -> Option<()> {
    prove_impl(
        p,
        options.wave64,
        true,
        Some((null, options.user_sgprs, snapshot)),
        conditional,
        retirement_exit,
        snapshot
            && options.wave64
            && options.float_mode == 0xc0
            && !options.ieee
            && options.dx10_clamp == Some(true),
    )
}

fn vcc_integer_source(p: &[Inst], k: usize, r: u32) -> Option<&'static str> {
    for i in p[..k].iter().rev() {
        if crate::cfg::is_branch(i.name()) {
            return None;
        }
        if i.encoding().name == "ENC_SMEM" {
            let (d, n) = super::tx::Tx::pixel_snapshot_span(i).ok()?;
            if (d..d + n).contains(&r) {
                return Some(i.name());
            }
        } else if compare_destination(i) == Some(VCC_LO)
            || i.name().contains("_CO_")
            || i.field("SDST") == Some(VCC_LO) && i.name().ends_with("64")
        {
            return None;
        } else if i.field("SDST") == Some(r) {
            return Some(i.name());
        }
    }
    None
}

fn prove_impl(
    p: &[Inst],
    wide: bool,
    pixel: bool,
    discard: Option<(usize, u32, bool)>,
    conditional: Option<&super::DiscardSnapshotGuard>,
    retirement_exit: Option<usize>,
    measured_discard: bool,
) -> Option<()> {
    let isa = p.first()?.isa;
    let mut pc = 0;
    let mut starts = Vec::with_capacity(p.len());
    for i in p {
        (i.isa == isa).then_some(())?;
        starts.push(pc);
        pc += i.words();
    }
    let mut incoming = vec![None; p.len()];
    incoming[0] = Some(State {
        uniform: (1 << discard.map_or(VCC_LO, |(_, users, _)| users.min(VCC_LO))) - 1,
        masks: 1 << EXEC_LO,
        scc: false,
        wide,
    });
    let mut pending = vec![0];
    let mut lod_join = None;
    while let Some(k) = pending.pop() {
        let mut state = incoming[k]?;
        let mut edge = |to: usize, s: State| {
            let slot = incoming.get_mut(to)?;
            let mut next = s;
            if let Some(prev) = *slot {
                next.uniform &= prev.uniform;
                next.masks &= prev.masks;
                next.scc &= prev.scc;
                if next == prev {
                    return Some(());
                }
            }
            *slot = Some(next);
            pending.push(to);
            Some(())
        };
        let i = &p[k];
        match i.name() {
            "S_ENDPGM" => continue,
            "S_CBRANCH_EXECZ" | "S_CBRANCH_SCC0"
                if discard.is_some_and(|(null, _, _)| {
                    i.field("SIMM16")
                        .and_then(|n| (starts[k] + i.words()).checked_add_signed(n as i16 as isize))
                        == Some(starts[null])
                }) => {}
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ"
                if conditional.is_some_and(|g| g.bypasses.contains_key(&k)) =>
            {
                (state.masks & (1 << VCC_LO) != 0).then_some(())?;
                let target = starts[k] + i.words() + i.field("SIMM16")? as usize;
                let join = starts.binary_search(&target).ok()?;
                lod_join = Some(join);
                edge(join, state)?;
            }
            "S_ADDK_I32" | "S_MULK_I32" if retirement_exit.is_some() => {
                let d = i.field("SDST")?;
                (d < VCC_LO && state.read(i, d, false)?.uniform).then_some(())?;
                state.write(d, false, SCALAR)?;
                state.scc |= i.name() == "S_ADDK_I32";
            }
            "V_SUB_F32"
                if discard.is_some_and(|(_, _, snapshot)| snapshot)
                    && super::tx::discard::clamped_vcc_sub(i) =>
            {
                state.read(i, VCC_LO, false)?.uniform.then_some(())?;
            }
            "V_CNDMASK_B32"
                if discard.is_some_and(|(_, _, snapshot)| snapshot)
                    && isa == crate::Isa::Ps5
                    && i.encoding().name == "VOP2_VOP_SDWA"
                    && matches!(i.raw[1] & 0xffff_ff00, 0x2606_0600 | 0x0616_0600) =>
            {
                state.read(i, VCC_LO, wide)?.mask.then_some(())?;
            }
            "V_ADD_F32" | "V_SUB_F32" | "V_MUL_F32" | "V_MAX_F32"
                if discard.is_some_and(|(_, _, snapshot)| snapshot)
                    && (super::ps5_pixel_sdwa_clamp(i)
                        || super::tx::discard::clamped_scalar_sub(i)
                        || i.name() == "V_SUB_F32"
                            && isa == crate::Isa::Ps5
                            && i.encoding().name == "VOP2_VOP_SDWA"
                            && i.raw[1] & 0x7f7f_ff00 == 0x0606_0600) =>
            {
                for (bank, src) in [("S0", "VSRC0"), ("S1", "VSRC1")] {
                    if i.field(bank)? == 1 {
                        let r = i.field(src)?;
                        let vcc_add = i.name() == "V_ADD_F32"
                            && r == VCC_LO
                            && bank == "S0"
                            && i.field("S1") == Some(0);
                        (vcc_add || matches!(r, 0..=105 | 128..=208 | 240..=248)).then_some(())?;
                        state.read(i, r, false)?.uniform.then_some(())?;
                    }
                }
            }
            "V_FMA_MIX_F32" if discard.is_some_and(|(_, _, snapshot)| snapshot) => {
                super::ps5_pixel_mix_sources(i)?;
                let [w, z, ..] = i.raw;
                let half = z >> 27 & 3;
                let sel = w >> 11 & 7;
                let abs = w >> 8 & 7;
                let neg = z >> 29;
                matches!(
                    (half, sel, abs, neg),
                    (3, 0 | 3, 0, 0)
                        | (3, 0, 0, 4)
                        | (2, 0 | 2, 0, 4)
                        | (2, 2, 7, 0)
                        | (2, 0, 3, 0)
                )
                .then_some(())?;
            }
            "S_ADD_I32" | "S_AND_B32" | "S_LSHL_B32"
                if discard.is_some_and(|(_, _, snapshot)| snapshot)
                    && wide
                    && i.encoding().name == "ENC_SOP2"
                    && matches!(i.field("SSRC0")?, VCC_LO | 107)
                    && matches!(i.field("SDST")?, VCC_LO | 107) =>
            {
                let d = i.field("SDST")?;
                let a = i.field("SSRC0")?;
                let b = i.field("SSRC1")?;
                let source = vcc_integer_source(p, k, a)?;
                let valid = match i.name() {
                    "S_ADD_I32" => {
                        d == a && source == "S_BUFFER_LOAD_DWORD" && matches!(b, 128..=208)
                    }
                    "S_LSHL_B32" => {
                        d == a && source == "S_BUFFER_LOAD_DWORD" && matches!(b, 128..160)
                    }
                    _ => source == "S_ADD_I32" && matches!(b, 128..=208),
                };
                (valid && state.read(i, a, false)?.uniform).then_some(())?;
                state.masks &= !(3 << VCC_LO);
                state.uniform |= 1 << d;
                state.scc = true;
            }
            "S_AND_B32" | "S_ADD_I32" | "S_PACK_LL_B32_B16"
                if discard.is_some_and(|(_, _, snapshot)| snapshot)
                    && wide
                    && i.encoding().name == "ENC_SOP2"
                    && matches!(i.field("SDST")?, VCC_LO | 107) =>
            {
                let d = i.field("SDST")?;
                let a = i.field("SSRC0")?;
                let b = i.field("SSRC1")?;
                let pack = i.name() == "S_PACK_LL_B32_B16";
                if pack {
                    (d == VCC_LO && (a == 107 && b == VCC_LO || a == VCC_LO && b < VCC_LO))
                        .then_some(())?;
                } else {
                    (a < VCC_LO
                        && matches!(b, 128..=208)
                        && (d == VCC_LO || i.name() == "S_ADD_I32"))
                        .then_some(())?;
                }
                (state.read(i, a, false)?.uniform && state.read(i, b, false)?.uniform)
                    .then_some(())?;
                state.masks &= !(1 << VCC_LO);
                state.uniform |= 1 << d;
                state.scc |= !pack;
            }
            "S_CSELECT_B64" if discard.is_some_and(|(_, _, snapshot)| snapshot) => {
                state.scc.then_some(())?;
                let a = state.read(i, i.field("SSRC0")?, true)?;
                let b = state.read(i, i.field("SSRC1")?, true)?;
                state.write(
                    i.field("SDST")?,
                    true,
                    Value {
                        uniform: a.uniform && b.uniform,
                        mask: a.mask && b.mask,
                    },
                )?;
            }
            "S_WQM_B32" | "S_WQM_B64" if discard.is_some() => {
                state.write(EXEC_LO, wide, MASK)?;
                state.scc = false;
            }
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                let offset = i.field("SIMM16")? as i16;
                let target = (starts[k] + i.words()).checked_add_signed(offset.into())?;
                if conditional.is_some_and(|g| g.alternatives.contains_key(&k)) {
                    state.scc = false;
                }
                edge(starts.binary_search(&target).ok()?, state)?;
                if i.name() == "S_BRANCH" {
                    continue;
                }
                state.scc.then_some(())?;
            }
            "S_CBRANCH_EXECZ" => {
                let offset = i.field("SIMM16")? as i16;
                let target = (starts[k] + i.words()).checked_add_signed(offset.into())?;
                let join = starts.binary_search(&target).ok()?;
                if conditional.is_some_and(|guard| join < guard.exit) {
                    (state.masks & (1 << EXEC_LO) != 0).then_some(())?;
                    edge(k + 1, state)?;
                    continue;
                }
                if retirement_exit == Some(k) {
                    (state.masks & (1 << EXEC_LO) != 0).then_some(())?;
                    edge(join, state)?;
                    edge(k + 1, state)?;
                    continue;
                }
                let body = p.get(k + 1..join)?;
                if body.is_empty()
                    || !body.iter().all(|i| {
                        matches!(i.name(), "V_MOV_B32" | "S_NOP")
                            && matches!(
                                i.encoding().name,
                                "ENC_VOP1" | "VOP1_INST_LITERAL" | "ENC_SOPP"
                            )
                    })
                    || !matches!(p[join].name(), "S_MOV_B32" | "S_MOV_B64")
                    || p[join].field("SDST") != Some(EXEC_LO)
                    || state.masks & (1 << EXEC_LO) == 0
                {
                    return None;
                }
                edge(join, state)?;
            }
            "V_SUB_F32" if lod_join == Some(k + 1) && super::tx::discard::lod_sub(i) => {}
            "EXP" if pixel && i.field("TGT")? <= 7 => (),
            "EXP" | "IMAGE_SAMPLE" | "IMAGE_LOAD" | "IMAGE_SAMPLE_LZ" | "IMAGE_SAMPLE_L"
            | "IMAGE_SAMPLE_B" | "IMAGE_SAMPLE_D" | "IMAGE_SAMPLE_C_LZ" | "IMAGE_GET_LOD"
            | "S_INST_PREFETCH"
                if discard.is_some() => {}
            "S_MOV_B32"
                if discard.is_some_and(|(_, users, snapshot)| {
                    snapshot && i.raw[0] == 0xbefc0300 | users
                }) => {}
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" | "V_INTERP_MOV_F32" | "V_INTERP_P1LL_F16"
            | "V_INTERP_P2_F16"
                if discard.is_some_and(|(_, _, snapshot)| snapshot) => {}
            "V_CMP_GE_F32" if measured_discard && super::valu::discard_ge_low(i) => {
                state.read(i, VCC_LO, false)?.uniform.then_some(())?;
                state.write(VCC_LO, true, MASK)?;
            }
            "V_CMP_EQ_F32"
                if wide
                    && super::valu::pixel_eq_alias(i)
                    && conditional.is_some_and(|g| {
                        g.ballots.values().flatten().any(|test| test.site == k)
                    }) =>
            {
                state.read(i, VCC_LO, false)?.uniform.then_some(())?;
                let rhs = i.field("VSRC1")?;
                state.read(i, rhs, false)?.uniform.then_some(())?;
                state.write(VCC_LO, true, MASK)?;
            }
            "S_MOV_B32"
                if wide
                    && conditional.is_some_and(|g| !g.ballots.is_empty())
                    && i.field("SDST") == Some(VCC_LO) =>
            {
                let src = i.field("SSRC0")?;
                (src < VCC_LO && state.read(i, src, false)?.uniform).then_some(())?;
                state.masks &= !(3 << VCC_LO);
                state.uniform |= 1 << VCC_LO;
            }
            _ if i.encoding().name == "ENC_SMEM"
                && discard.is_some_and(|(_, _, snapshot)| snapshot) =>
            {
                let (d, n) = super::tx::Tx::pixel_snapshot_span(i).ok()?;
                if d == VCC_LO && i.name() == "S_LOAD_DWORDX2"
                    || super::tx::discard::vcc_word_load(i, d, conditional)
                {
                    state.masks &= !(3 << VCC_LO);
                    if n == 1 {
                        state.uniform |= 1 << VCC_LO;
                    } else {
                        state.uniform &= !(3 << VCC_LO);
                    }
                } else if wide && super::tx::discard::vcc_data_load(i, d) {
                    state.masks &= !(3 << VCC_LO);
                    state.uniform = (state.uniform & !(3 << VCC_LO)) | (((1 << n) - 1) << d);
                } else {
                    (d + n <= VCC_LO).then_some(())?;
                    for r in d..d + n {
                        state.uniform |= 1 << r;
                        state.write(r, false, SCALAR)?;
                    }
                }
            }
            _ => state.step(i)?,
        }
        edge(k + 1, state)?;
    }
    Some(())
}

#[derive(Clone, Copy)]
struct Value {
    uniform: bool,
    mask: bool,
}

const MASK: Value = Value {
    uniform: false,
    mask: true,
};
const SCALAR: Value = Value {
    uniform: true,
    mask: false,
};

fn registers(c: u32, wide: bool) -> Option<u128> {
    if !matches!(c, 0..=VCC_LO | EXEC_LO) || wide && !c.is_multiple_of(2) {
        return None;
    }
    Some((if wide { 3 } else { 1 }) << c)
}

impl State {
    fn read(&self, i: &Inst, c: u32, wide: bool) -> Option<Value> {
        let splat = match c {
            107 if !wide && self.uniform & (1 << 107) != 0 => return Some(SCALAR),
            NULL | 128 | 193 => true,
            129..=192 | 194..=208 | 240..=248 => false,
            253 if self.scc => false,
            255 => match i.field("LITERAL")? {
                0 => true,
                u32::MAX => !wide,
                _ => false,
            },
            _ => {
                let bits = registers(c, wide)?;
                return Some(Value {
                    uniform: self.uniform & bits == bits,
                    mask: wide == self.wide && self.masks & (1 << c) != 0,
                });
            }
        };
        Some(Value {
            uniform: true,
            mask: splat,
        })
    }

    fn write(&mut self, d: u32, wide: bool, v: Value) -> Option<()> {
        if d == NULL {
            return Some(());
        }
        let bits = registers(d, wide)?;
        let mask = v.mask && wide == self.wide;
        if d == EXEC_LO || d == VCC_LO {
            mask.then_some(())?;
        } else if self.wide && !wide {
            (self.uniform & bits != 0).then_some(())?;
        }
        (mask || v.uniform).then_some(())?;
        self.uniform &= !bits;
        self.masks &= !bits;
        if self.wide {
            self.masks &= !(1 << (d & !1));
        }
        if v.uniform && d < VCC_LO {
            self.uniform |= bits;
        }
        if mask {
            self.masks |= 1 << d;
        }
        Some(())
    }

    fn step(&mut self, i: &Inst) -> Option<()> {
        if i.isa == crate::Isa::Ps5
            && matches!(
                i.name(),
                "V_CMPX_TRU_F16"
                    | "V_CMPX_TRU_F32"
                    | "V_CMPX_TRU_F64"
                    | "V_CMPX_T_I32"
                    | "V_CMPX_T_U32"
                    | "V_CMPX_T_I64"
                    | "V_CMPX_T_U64"
            )
        {
            return Some(());
        }
        if let Some(dst) = ps5_zero_ballot(i) {
            self.write(dst, self.wide, MASK)?;
            if dst != NULL {
                self.uniform |= registers(dst, self.wide)?;
            }
            return Some(());
        }
        match i.encoding().name {
            "ENC_VOP1"
            | "VOP1_INST_LITERAL"
            | "ENC_VOP2"
            | "VOP2_INST_LITERAL"
            | "ENC_VOPC"
            | "VOPC_INST_LITERAL"
            | "VOPC_VOP_SDWA_SDST_ENC"
            | "ENC_VOP3"
            | "VOP3_INST_LITERAL"
            | "VOP3_SDST_ENC"
            | "VOP3_SDST_ENC_INST_LITERAL" => self.vector(i),
            "ENC_SOP1" | "SOP1_INST_LITERAL" | "ENC_SOP2" | "SOP2_INST_LITERAL" | "ENC_SOPC"
            | "SOPC_INST_LITERAL" => self.scalar(i),
            "ENC_SOPP" => matches!(
                i.name(),
                "S_NOP" | "S_WAITCNT" | "S_CLAUSE" | "S_WAITCNT_DEPCTR"
            )
            .then_some(()),
            "ENC_EXP" => matches!(i.field("TGT")?, 12 | 32..=63).then_some(()),
            "ENC_SMEM" | "ENC_FLAT_GLBL" | "ENC_MUBUF" => self.load(i),
            _ => None,
        }
    }

    fn scalar(&mut self, i: &Inst) -> Option<()> {
        let name = i.name();
        let wide = name.ends_with("64");
        let a = self.read(i, i.field("SSRC0")?, wide)?;
        if i.encoding().name.contains("SOPC") {
            let b = self.read(i, i.field("SSRC1")?, wide)?;
            self.scc = a.uniform && b.uniform;
            return self.scc.then_some(());
        }
        let d = i.field("SDST")?;
        if name.contains("_SAVEEXEC_") || name.contains("_WREXEC_") {
            (wide == self.wide && a.mask && d != EXEC_LO).then_some(())?;
            self.scc = false;
            self.uniform &= !registers(EXEC_LO, wide)?;
            return self.write(d, wide, MASK);
        }
        let op = name
            .strip_suffix("_B32")
            .or_else(|| name.strip_suffix("_B64"));
        let value = match op {
            Some("S_MOV") => a,
            Some("S_NOT") => {
                self.scc = a.uniform;
                a
            }
            Some(
                "S_AND" | "S_OR" | "S_XOR" | "S_ANDN2" | "S_ORN2" | "S_NAND" | "S_NOR" | "S_XNOR",
            ) => {
                let b = self.read(i, i.field("SSRC1")?, wide)?;
                self.scc = a.uniform && b.uniform;
                Value {
                    uniform: self.scc,
                    mask: a.mask && b.mask,
                }
            }
            _ => {
                let b = self.read(i, i.field("SSRC1")?, wide)?;
                (a.uniform && b.uniform).then_some(())?;
                match name {
                    "S_ADD_U32" | "S_SUB_U32" | "S_ADD_I32" | "S_SUB_I32" | "S_LSHL_B32"
                    | "S_LSHR_B32" | "S_ASHR_I32" => self.scc = true,
                    "S_ADDC_U32" | "S_SUBB_U32" | "S_CSELECT_B32" if self.scc => (),
                    "S_MUL_I32" => (),
                    _ => return None,
                }
                SCALAR
            }
        };
        self.write(d, wide, value)
    }

    fn vector(&mut self, i: &Inst) -> Option<()> {
        let name = i.name();
        let cmp = name.starts_with("V_CMP");
        let carry = name.contains("_CO_");
        let encoding = i.encoding().name;
        let extended = encoding.contains("VOP3");
        let sdwa = encoding == "VOPC_VOP_SDWA_SDST_ENC";
        let dest = if name.starts_with("V_CMPX_") {
            Some(EXEC_LO)
        } else if cmp || carry {
            Some(if sdwa && i.field("SD")? == 1 {
                i.field("SDST")?
            } else if !extended {
                VCC_LO
            } else if cmp {
                i.field("VDST")?
            } else {
                i.field("SDST")?
            })
        } else {
            None
        };
        if [
            "LANE", "MOVREL", "MBCNT", "PERM", "WAVE", "DIV_", "_DPP", "SWAPREL",
        ]
        .iter()
        .any(|part| name.contains(part))
        {
            return None;
        }
        let mut mask = VCC_LO;
        for operand in i.op().operands.iter().filter(|o| o.input) {
            let Some(field) = operand.field else { continue };
            let c = i.field(field)?;
            if operand.format == "NUM_M64" {
                mask = c;
            } else if if sdwa {
                match field {
                    "VSRC0" => i.field("S0")? == 1,
                    "VSRC1" => i.field("S1")? == 1,
                    _ => return None,
                }
            } else {
                !matches!(field, "VSRC1" | "LITERAL") && c < 256
            } {
                let wide = operand.bits == 64;
                self.read(i, c, wide)?.uniform.then_some(())?;
                if self.wide
                    && let Some(d) = dest
                    && d != NULL
                    && c < 128
                    && c != NULL
                {
                    (registers(d, true)? & registers(c, wide)? == 0).then_some(())?;
                }
            }
        }
        if name == "V_CNDMASK_B32" || name.contains("_CO_CI_") {
            self.read(i, mask, self.wide)?.mask.then_some(())?;
        }
        if let Some(d) = dest {
            self.write(d, self.wide, MASK)?;
        }
        Some(())
    }

    fn load(&mut self, i: &Inst) -> Option<()> {
        let range = |start: u32, count: u32| {
            (start + count <= VCC_LO
                && (start..start + count).all(|r| self.uniform & (1 << r) != 0))
            .then_some(())
        };
        let name = i.name();
        if name.starts_with("GLOBAL_LOAD_") {
            let addr = i.field("SADDR")?;
            if addr != NULL {
                range(addr, 2)?;
            }
            return (i.field("LDS")? == 0).then_some(());
        }
        self.read(i, i.field("SOFFSET")?, false)?
            .uniform
            .then_some(())?;
        if name.starts_with("BUFFER_LOAD_") {
            (i.field("LDS")? == 0).then_some(())?;
            return range(4 * i.field("SRSRC")?, 4);
        }
        let (ty, words) = if let Some(ty) = name.strip_prefix("S_BUFFER_LOAD_") {
            (ty, 4)
        } else {
            (name.strip_prefix("S_LOAD_")?, 2)
        };
        range(2 * i.field("SBASE")?, words)?;
        let n = match ty {
            "DWORD" => 1,
            "DWORDX2" => 2,
            "DWORDX4" => 4,
            "DWORDX8" => 8,
            "DWORDX16" => 16,
            _ => return None,
        };
        let d = i.field("SDATA")?;
        (d + n <= VCC_LO).then_some(())?;
        for r in d..d + n {
            self.write(r, false, SCALAR)?;
        }
        Some(())
    }
}
