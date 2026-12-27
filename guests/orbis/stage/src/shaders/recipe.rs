//! Acyclic, dispatch-uniform V# recipes for the single-work-item raw path.

use relift_gpu_amdgpu::Inst;
use std::collections::BTreeMap;

const MAX: usize = 128;
const SGPRS: usize = 106;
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
        r @ 0..=105 => return state[r as usize],
        c @ 128..=192 => c - 128,
        c @ 193..=208 => 192u32.wrapping_sub(c),
        255 if i.words() == 2 => i.raw[1],
        _ => return None,
    };
    append(ops, 0, value, 0)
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
