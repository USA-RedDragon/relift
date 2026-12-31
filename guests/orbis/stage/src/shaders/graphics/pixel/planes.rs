//! RDNA 2 wait counters, covered-lane projection and uniform SCC0 join.

use super::{Inst, State, Value};

pub(in super::super) fn prove(p: &[Inst]) -> Result<(), String> {
    for skip in [false, true] {
        path(p, skip)?;
    }
    Ok(())
}

fn path(p: &[Inst], skip: bool) -> Result<(), String> {
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: 0,
        exported: false,
    };
    let mut blocked = 0u128;
    let mut constants = 0u128;
    let mut written = 0u128;
    let mut sample_ids = [0u32; 256];
    let mut issued = 0u32;
    let mut count = 0u32;
    let mut whole = false;
    let mut saved = false;
    let mut restored = false;
    let mut branch = false;
    let mut remaining = 0usize;
    let mut loads = 0usize;
    let error = |why: &str| format!("plane snapshot {why}");
    for (index, i) in p.iter().enumerate() {
        if remaining > 0 {
            remaining = remaining
                .checked_sub(i.words())
                .ok_or_else(|| error("branch target"))?;
            continue;
        }
        let [w, x, ..] = i.raw;
        let op = i.name();
        let field = |k| i.field(k).ok_or_else(|| error("instruction fields"));
        let literal = |s: u32| s < 106 && constants & (1 << s) != 0 && blocked & (1 << s) == 0;
        match op {
            "S_ENDPGM"
                if state.exported
                    && index + 1 == p.len()
                    && restored
                    && branch
                    && count == 0
                    && blocked == 0
                    && loads == if skip { 5 } else { 6 }
                    && issued == if skip { 3 } else { 4 } =>
            {
                return Ok(());
            }
            _ if state.exported => return Err(error("after export")),
            "S_INST_PREFETCH" => (),
            "S_MOV_B32" if w == 0xbefc0302 && !state.primitive && written & 4 == 0 => {
                state.primitive = true
            }
            "S_MOV_B64" if w == 0xbeea047e && !saved && !restored && loads == 5 => saved = true,
            "S_WQM_B64" if w == 0xbefe0a7e && saved && !whole && !state.uniform_scc => whole = true,
            "S_MOV_B64" if w == 0xbefe046a && saved && whole && branch && count == 0 => {
                whole = false;
                saved = false;
                restored = true;
            }
            "S_LOAD_DWORDX2" | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16" => {
                let &(root, n) = [(0, 16u32), (0, 8), (0, 2), (106, 8), (106, 16), (0, 8)]
                    .get(loads)
                    .ok_or_else(|| error("load count"))?;
                let d = (w >> 6) & 127;
                let mask = ((1u128 << n) - 1) << d;
                if (w & 63) * 2 != root
                    || w >> 18 & 255
                        != match n {
                            2 => 1,
                            8 => 3,
                            _ => 4,
                        }
                    || (n == 2 && d != 106)
                    || (n != 2 && (d + n > 106 || d % 4 != 0))
                    || mask & blocked != 0
                    || (root == 106 && (blocked >> 106 != 0 || saved))
                    || (loads == 5) != branch
                    || (loads == 5 && (skip || !whole))
                {
                    return Err(error("load order or pending alias"));
                }
                written |= mask;
                blocked |= mask;
                constants &= !mask;
                if root == 106 {
                    constants |= mask;
                }
                loads += 1;
            }
            "S_MOV_B64" | "S_MOVK_I32" | "S_BFM_B32" if (w >> 16 & 127) < 106 => {
                let d = (w >> 16) & 127;
                let mask = if op == "S_MOV_B64" { 3u128 } else { 1 } << d;
                if mask & blocked != 0 {
                    return Err(error("sampler clobbers pending load"));
                }
                written |= mask;
                constants &= !mask;
            }
            "S_WAITCNT" => {
                if (w >> 8) & 63 == 0 {
                    blocked = 0;
                }
                count = count.min((w & 15) | ((w >> 10) & 48));
                for (v, &sample_id) in state.values.iter_mut().zip(&sample_ids) {
                    if *v == Value::Pending && sample_id <= issued - count {
                        *v = Value::Ready;
                    }
                }
            }
            "S_CMP_LG_U32"
                if !branch
                    && whole
                    && literal((w >> 8) & 255)
                    && (128..=208).contains(&(w & 255)) =>
            {
                state.uniform_scc = true
            }
            "S_CBRANCH_SCC0"
                if state.uniform_scc
                    && !branch
                    && whole
                    && issued == 3
                    && count == 0
                    && loads == 5 =>
            {
                branch = true;
                if skip {
                    remaining = field("SIMM16")? as usize;
                }
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                state.interpolate_params(i, true, 8)?;
                if !whole {
                    return Err(error("interpolation outside WQM"));
                }
            }
            "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ" if whole && (op == "IMAGE_SAMPLE_LZ") == branch => {
                let vol = op == "IMAGE_SAMPLE_LZ";
                let t = (x >> 16 & 31) * 4;
                let v = x & 255;
                let d = (x >> 8 & 255) as usize;
                let n = if vol { 3 } else { 1 };
                if blocked & (255u128 << t) != 0
                    || v + if vol { 3 } else { 2 } > 256
                    || d + n > 256
                    || (vol && (skip || loads != 6))
                {
                    return Err(error("sample descriptor or register range"));
                }
                for k in 0..if vol { 3 } else { 2 } {
                    state.require(v + k)?;
                }
                if state.values[d..d + n].contains(&Value::Pending) {
                    return Err(error("sample overwrites pending result"));
                }
                issued += 1;
                count += 1;
                state.values[d..d + n].fill(Value::Pending);
                sample_ids[d..d + n].fill(issued);
            }
            "V_MAC_F32" | "V_MUL_F32" | "V_MAX_F32" | "V_CVT_PKRTZ_F16_F32" | "V_MAD_F32"
                if whole || restored =>
            {
                let mad = op == "V_MAD_F32";
                if mad && (i.encoding().name != "ENC_VOP3" || w & 0xff00 != 0 || x >> 27 != 0)
                    || !mad && i.encoding().name != "ENC_VOP2"
                {
                    return Err(error("vector modifiers"));
                }
                let d = field("VDST")?;
                for code in [
                    field("SRC0")?,
                    if mad {
                        field("SRC1")?
                    } else {
                        256 + field("VSRC1")?
                    },
                    if mad { field("SRC2")? } else { 256 + d },
                ]
                .into_iter()
                .take(if mad || op == "V_MAC_F32" { 3 } else { 2 })
                {
                    if code >= 256 {
                        state.require(code - 256)?;
                    } else if !literal(code) {
                        return Err(error("unready scalar operand"));
                    }
                }
                let slot = &mut state.values[d as usize];
                if *slot == Value::Pending {
                    return Err(error("pending vector overwrite"));
                }
                *slot = if op == "V_CVT_PKRTZ_F16_F32" {
                    Value::Packed
                } else {
                    Value::Ready
                };
            }
            "EXP" if restored && w == 0xf8001c0f => {
                for r in [x & 255, (x >> 8) & 255] {
                    if state.require(r)? != Value::Packed {
                        return Err(error("packed output"));
                    }
                }
                state.exported = true;
            }
            _ => return Err(error(op)),
        }
    }
    Err(error("missing export or wait"))
}
