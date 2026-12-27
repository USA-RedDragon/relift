//! Acyclic, dispatch-uniform V# recipes for the single-work-item raw path.

use relift_gpu_amdgpu::{Inst, table::Kind};
use std::collections::BTreeMap;

const MAX: usize = 128;
const VCC_LO: usize = 106;
const SGPRS: usize = VCC_LO + 2;
type State = [Option<u32>; SGPRS];
pub(super) type Recipe = Vec<[u32; 3]>;

fn append(ops: &mut Recipe, op: u32, a: u32, b: u32) -> Option<u32> {
    if ops.len() >= MAX {
        return None;
    }
    let out = ops.len() as u32;
    ops.push([op, a, b]);
    Some(out)
}

fn source(i: &Inst, state: &State, ops: &mut Recipe) -> Option<u32> {
    let value = match i.field("SSRC0")? {
        r if (r as usize) < SGPRS => return state[r as usize],
        c @ 128..=192 => c - 128,
        c @ 193..=208 => 192u32.wrapping_sub(c),
        255 if i.words() == 2 => i.raw[1],
        _ => return None,
    };
    append(ops, 0, value, 0)
}

fn clobber(i: &Inst, state: &mut State) -> Option<()> {
    let enc = i.encoding().name;
    for o in i.op().operands.iter().filter(|o| o.output) {
        let reg = match o.kind {
            Kind::Vcc => VCC_LO,
            Kind::Sreg
                if enc.contains("VOPC") && enc.contains("SDWA") && i.field("SD") == Some(0) =>
            {
                VCC_LO
            }
            Kind::Sreg | Kind::Sdst => i.field(o.field?)? as usize,
            Kind::Exec | Kind::Vgpr => continue,
            _ => return None,
        };
        for half in reg..reg + usize::from(o.bits).div_ceil(32) {
            if let Some(word) = state.get_mut(half) {
                *word = None;
            }
        }
    }
    Some(())
}

fn join(incoming: &mut Option<State>, state: State) {
    if let Some(before) = incoming {
        for (dst, src) in before.iter_mut().zip(state) {
            if *dst != src {
                *dst = None;
            }
        }
    } else {
        *incoming = Some(state);
    }
}

/// Prove a single descriptor shared by every reachable raw operand. Separate
/// definition IDs preserve dominance at joins, even for equal constants.
/// Memory loads cannot participate until SMEM has its own validated view.
pub(super) fn build(p: &[Inst], users: u32) -> Option<(u32, i32, i32, Recipe)> {
    if p.is_empty() || p.len() > MAX || users > 16 {
        return None;
    }
    let mut ops = Vec::with_capacity(MAX);
    let mut initial = [None; SGPRS];
    for r in 0..users {
        initial[r as usize] = append(&mut ops, 1, r, 0);
    }
    let mut pcs = BTreeMap::new();
    let mut pc = 0;
    for (k, i) in p.iter().enumerate() {
        pcs.insert(pc, k);
        pc += i.words();
    }
    let mut flow = vec![None; p.len()];
    flow[0] = Some(initial);
    let mut descriptor = None;
    let mut first = i32::MAX;
    let mut end = 0;

    let mut cursor = 0;
    for (k, i) in p.iter().enumerate() {
        cursor += i.words();
        let Some(mut state) = flow[k] else {
            continue;
        };
        let n = i.name();
        match n {
            "S_MOV_B32" | "S_MOVK_I32" | "S_BITSET1_B32" => {
                let dst = i.field("SDST")? as usize;
                if dst >= SGPRS {
                    return None;
                }
                let ins = match n {
                    "S_MOVK_I32" => {
                        append(&mut ops, 0, i.field("SIMM16")? as i16 as i32 as u32, 0)?
                    }
                    "S_MOV_B32" => {
                        let src = source(i, &state, &mut ops)?;
                        append(&mut ops, 3, src, 0)?
                    }
                    _ => {
                        let old = state[dst]?;
                        let src = source(i, &state, &mut ops)?;
                        append(&mut ops, 2, old, src)?
                    }
                };
                state[dst] = Some(ins);
            }
            "S_MOV_B64" => {
                let dst = i.field("SDST")? as usize;
                let src = i.field("SSRC0")? as usize;
                if dst + 1 >= SGPRS || src + 1 >= SGPRS || (dst | src) & 1 != 0 {
                    return None;
                }
                let words = [state[src], state[src + 1]];
                for (half, word) in words.into_iter().enumerate() {
                    state[dst + half] = match word {
                        Some(id) => Some(append(&mut ops, 3, id, 0)?),
                        None => None,
                    };
                }
            }
            "S_ADD_U32"
            | "S_ADDC_U32"
            | "S_ADD_I32"
            | "S_SUB_U32"
            | "S_SUBB_U32"
            | "S_SUB_I32"
            | "S_OR_B32"
            | "S_AND_B32"
            | "S_LSHL_B32"
            | "S_LSHR_B32"
            | "S_LSHL_B64"
            | "S_LSHR_B64"
            | "S_CSELECT_B32"
            | "S_CSELECT_B64"
            | "S_ADDK_I32"
            | "V_READFIRSTLANE_B32"
            | "V_READLANE_B32"
            | "V_ADD_CO_U32"
            | "V_ADD_CO_CI_U32"
            | "V_SUB_CO_U32"
            | "V_SUB_CO_CI_U32"
            | "V_SUBREV_CO_U32"
            | "V_SUBREV_CO_CI_U32" => clobber(i, &mut state)?,
            n if n.starts_with("V_CMP_") || n.starts_with("V_CMPX_") => clobber(i, &mut state)?,
            "BUFFER_LOAD_DWORD" | "BUFFER_STORE_DWORD" => {
                if i.field("SOFFSET") != Some(128)
                    || ["IDXEN", "OFFEN", "TFE", "LDS", "GLC", "SLC", "DLC"]
                        .iter()
                        .any(|f| i.field(f) != Some(0))
                {
                    return None;
                }
                let r = 4 * i.field("SRSRC")?;
                let four = [
                    *state.get(r as usize)?,
                    *state.get(r as usize + 1)?,
                    *state.get(r as usize + 2)?,
                    *state.get(r as usize + 3)?,
                ];
                let four = [four[0]?, four[1]?, four[2]?, four[3]?];
                if descriptor.is_some_and(|old| old != (r, four)) {
                    return None;
                }
                descriptor = Some((r, four));
                let offset = i.field("OFFSET")? as i32;
                if offset % 4 != 0 {
                    return None;
                }
                first = first.min(offset);
                end = end.max(offset + 4);
            }
            "S_WAITCNT" | "S_NOP" => {}
            "S_ENDPGM" => continue,
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                let d = i.field("SIMM16")? as i16;
                if d < 0 {
                    return None;
                }
                join(flow.get_mut(*pcs.get(&(cursor + d as usize))?)?, state);

                if n == "S_BRANCH" {
                    continue;
                }
            }
            _ => return None,
        }
        join(flow.get_mut(k + 1)?, state);
    }
    let (r, words) = descriptor?;
    if words == [r, r + 1, r + 2, r + 3] {
        return None;
    }
    for word in words {
        append(&mut ops, 3, word, 0)?;
    }
    Some((r, first, end - first, ops))
}
