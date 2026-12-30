use relift_gpu_amdgpu::cfg::Layout;
use relift_gpu_amdgpu::{Decode, Inst, Isa};

const NOP: u32 = 0xbf80_0000;

enum Condition {
    Draw,
    Ballot(u32),
    Empty { save: u32, compare: u32 },
    Wave,
}

fn classify(prefix: &[Inst], branch: &str) -> Condition {
    let scalar = matches!(branch, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1");
    let vcc = matches!(branch, "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ");
    let exec = matches!(branch, "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ");
    if let [.., a, b] = prefix {
        let [x, y] = [a.raw[0], b.raw[0]];
        if exec
            && a.name() == "S_MOV_B64"
            && a.field("SSRC0") == Some(126)
            && b.encoding().name == "ENC_VOPC"
            && matches!(b.name(), "V_CMPX_LT_F32" | "V_CMPX_GT_F32")
        {
            return Condition::Empty {
                save: x,
                compare: y,
            };
        }
        if (exec || scalar || vcc)
            && b.name() == "S_AND_SAVEEXEC_B64"
            && b.field("SSRC0") == Some(106)
            && a.encoding().name == "ENC_VOPC"
            && matches!(a.name(), "V_CMP_LT_F32" | "V_CMP_GT_F32")
        {
            let d = y >> 16 & 127;
            if !(d..=d + 1).contains(&(x & 511)) {
                return Condition::Empty {
                    save: 0xbe80_047e | d << 16,
                    compare: x | (16 << 17),
                };
            }
        }
        if vcc
            && a.encoding().name == "ENC_VOP1"
            && a.name() == "V_MOV_B32"
            && b.encoding().name == "ENC_VOPC"
            && matches!(b.name(), "V_CMP_EQ_U32" | "V_CMP_NE_U32")
            && x >> 17 & 255 == y >> 9 & 255
            && matches!(x & 511, 128..=208)
            && y & 511 <= 105
        {
            let op = if b.name() == "V_CMP_EQ_U32" { 6 } else { 7 };
            return Condition::Ballot(0xbf00_0000 | op << 16 | (x & 255) << 8 | (y & 255));
        }
    }
    if scalar {
        Condition::Draw
    } else {
        Condition::Wave
    }
}

fn local(i: &Inst) -> bool {
    if i.name() == "S_NOP" {
        return true;
    }
    matches!(
        i.encoding().name,
        "ENC_VOP1" | "VOP1_INST_LITERAL" | "ENC_VOP2" | "ENC_VOP3"
    ) && matches!(
        i.name(),
        "V_MOV_B32"
            | "V_ADD_F32"
            | "V_SUB_F32"
            | "V_SUBREV_F32"
            | "V_MUL_F32"
            | "V_MIN_F32"
            | "V_MAX_F32"
            | "V_MAD_F32"
            | "V_FMA_F32"
            | "V_MAC_F32"
            | "V_FMAC_F32"
            | "V_RCP_F32"
            | "V_RSQ_F32"
            | "V_SIN_F32"
            | "V_COS_F32"
            | "V_SQRT_F32"
            | "V_LOG_F32"
            | "V_EXP_F32"
            | "V_FRACT_F32"
            | "V_CVT_I32_F32"
            | "V_CVT_U32_F32"
            | "V_CVT_F32_I32"
            | "V_CVT_F32_U32"
            | "V_LSHLREV_B32"
            | "V_LSHRREV_B32"
            | "V_ASHRREV_I32"
            | "V_AND_B32"
            | "V_OR_B32"
            | "V_XOR_B32"
            | "V_ADD_NC_U32"
            | "V_SUB_NC_U32"
            | "V_SUBREV_NC_U32"
            | "V_AND_OR_B32"
            | "V_LSHL_OR_B32"
    )
}

mod vote;

pub(super) fn project(p: &[Inst]) -> Result<Vec<Inst>, String> {
    ordinary(p).or_else(|old| {
        if !matches!(
            old,
            "branch needs actual wave reduction"
                | "branch mask entry or restore"
                | "branch empty-mask read or effect"
        ) {
            return Err(old.to_owned());
        }
        vote::strip(p)
            .and_then(|q| ordinary(&q))
            .map_err(|e| format!("{old}; image: {e}"))
    })
}

fn ordinary(p: &[Inst]) -> Result<Vec<Inst>, &'static str> {
    let layout = Layout::new(p).ok_or("branch layout")?;
    let mut entries = vec![0usize; p.len()];
    for (k, i) in p.iter().enumerate() {
        if i.name().starts_with("S_BRANCH") || i.name().starts_with("S_CBRANCH_") {
            let end = layout
                .target(k)
                .filter(|&j| k < j && j < p.len())
                .ok_or("branch backward or unresolved")?;
            entries[end] += 1;
        }
    }
    let mut out = Vec::with_capacity(p.len());
    let mut replace = vec![None; p.len()];
    let mut projected_vcc = false;
    for (k, i) in p.iter().enumerate() {
        let name = i.name();
        if !name.starts_with("S_CBRANCH_") {
            continue;
        }
        if !matches!(
            name,
            "S_CBRANCH_EXECZ"
                | "S_CBRANCH_EXECNZ"
                | "S_CBRANCH_VCCZ"
                | "S_CBRANCH_VCCNZ"
                | "S_CBRANCH_SCC0"
                | "S_CBRANCH_SCC1"
        ) {
            return Err("branch unknown condition");
        }
        let positive = name.ends_with("NZ") || name.ends_with("SCC1");
        match classify(&p[..k], name) {
            Condition::Draw if k > 0 && vote::witness(&p[k - 1], name) => {
                return Err("branch needs actual wave reduction");
            }
            Condition::Draw => continue,
            Condition::Wave => return Err("branch needs actual wave reduction"),
            Condition::Ballot(test) => {
                if entries[k - 1] != 0 || entries[k] != 0 {
                    return Err("branch ballot entry");
                }
                projected_vcc = true;
                replace[k - 1] = Some(test);
                let opcode = if positive { 0xbf85_0000 } else { 0xbf84_0000 };
                replace[k] = Some(opcode | (i.raw[0] & 0xffff));
            }
            Condition::Empty { save, compare } => {
                let end = layout.target(k).ok_or("branch mask target")?;
                let d = save >> 16 & 127;
                if d > 104
                    || !d.is_multiple_of(2)
                    || p[end].raw[0] != 0xbefe_0400 | d
                    || entries[end] != 1
                    || entries[k - 1..end].iter().any(|&n| n != 0)
                {
                    return Err("branch mask entry or restore");
                }
                if !p[k + 1..end].iter().all(local) {
                    return Err("branch empty-mask read or effect");
                }
                projected_vcc |= p[k - 1].name() == "S_AND_SAVEEXEC_B64";
                replace[k - 2] = Some(save);
                replace[k - 1] = Some(compare);
                replace[k] = Some(NOP);
                if positive {
                    replace[k + 1..end].fill(Some(NOP));
                }
            }
        }
    }
    for (i, new) in p.iter().zip(replace) {
        if projected_vcc
            && (i.name() == "S_MOV_B64" && matches!(i.field("SDST"), Some(106))
                || i.name() == "V_CNDMASK_B32"
                || i.field("SSRC0") == Some(106) && i.name() != "S_AND_SAVEEXEC_B64")
        {
            return Err("branch VCC escapes projected predicate");
        }
        if let Some(word) = new {
            let op = Isa::Ps5
                .decode(&[word])
                .map_err(|_| "branch projection encoding")?;
            out.extend(std::iter::repeat_n(op, i.words()));
        } else {
            out.push(*i);
        }
    }
    Ok(out)
}
