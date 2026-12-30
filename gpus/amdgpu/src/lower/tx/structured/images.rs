use super::coverage::{Coverage, Ready};
use super::{Body, FrozenLoad, Graph, Plan, Res, Step, Tail, stop};
use crate::{Inst, ps5};

#[cfg(test)]
mod tests;

fn slot(loads: &[FrozenLoad], site: usize, base: u32, width: u32) -> Res<u32> {
    let end = base + width;
    let span = loads.iter().rev().find(|l| {
        l.site < site && l.dst < end && base < l.dst + l.words
    });
    match span {
        Some(l) if !l.guarded && l.dst <= base && end <= l.dst + l.words => {
            Ok(l.offset + (base - l.dst))
        }
        _ => Err(stop("image needs one frozen descriptor or sampler span")),
    }
}

pub(super) fn coordinates(i: &Inst) -> Res<Vec<u32>> {
    let [w, z, ..] = i.raw;
    let count = match (i.name(), i.op().opcode) {
        ("IMAGE_SAMPLE", 32) if w & !0xf00 == 0xf080_0008 => 2,
        ("IMAGE_SAMPLE", 160) if ps5::sample_160(&i.raw) => 2,
        ("IMAGE_SAMPLE_B", 165) if ps5::sample_165(&i.raw) => 3,
        _ => return Err(stop("implicit image encoding or modifiers")),
    };
    if i.field("DIM") != Some(1) || z >> 26 != 0 || w & 0xf00 == 0 {
        return Err(stop("implicit image requires normalized 2D FP32"));
    }
    let base = z & 255;
    let xy = [base, i.field("VADDRA").unwrap_or(base + 1), i.field("VADDRB").unwrap_or(base + 2)];
    Ok(xy[..count].to_vec())
}

pub(super) fn arithmetic(i: &Inst) -> Option<(u32, Vec<u32>)> {
    let [w, z, ..] = i.raw;
    let d = w >> 17 & 255;
    let a = w & 511;
    let b = 256 + (w >> 9 & 255);
    let n = i.name();
    let acc = matches!(n, "V_MAC_F32" | "V_FMAC_F32");
    match (i.encoding().name, n) {
        (
            "ENC_VOP1",
            "V_RCP_F32" | "V_RSQ_F32" | "V_SQRT_F32" | "V_LOG_F32" | "V_EXP_F32"
            | "V_FRACT_F32" | "V_CVT_I32_F32" | "V_CVT_U32_F32" | "V_CVT_F32_I32"
            | "V_CVT_F32_U32",
        ) if a >= 256 => Some((d, vec![a])),
        ("ENC_VOP2", _) if acc && a != 255 => Some((d, vec![a, b, 256 + d])),
        (
            "ENC_VOP2",
            "V_LSHLREV_B32" | "V_LSHRREV_B32" | "V_ASHRREV_I32" | "V_AND_B32"
            | "V_OR_B32" | "V_XOR_B32" | "V_ADD_NC_U32" | "V_SUB_NC_U32" | "V_SUBREV_NC_U32",
        ) if a != 255 => Some((d, vec![a, b])),
        ("VOP2_INST_LITERAL", "V_MADMK_F32" | "V_MADAK_F32" | "V_FMAMK_F32" | "V_FMAAK_F32")
            if a != 255 => Some((d, vec![a, b])),
        ("ENC_VOP3", _) if w & 0xff00 == 0 && z >> 27 == 0 => {
            let dst = w & 255;
            let [x, y, q] = [z & 511, z >> 9 & 511, z >> 18 & 511];
            if [x, y, q].contains(&255) {
                return None;
            }
            match n {
                "V_MAD_F32" | "V_FMA_F32" | "V_AND_OR_B32" | "V_LSHL_OR_B32" => {
                    Some((dst, vec![x, y, q]))
                }
                _ if acc && q == 0 => Some((dst, vec![x, y, 256 + dst])),
                _ => None,
            }
        }
        _ => None,
    }
}

pub(super) fn prove(
    graph: &Graph,
    plan: &Plan,
    loads: &[FrozenLoad],
    images: &[[u32; 2]],
    coverage: &Coverage<'_>,
    addr: u32,
) -> Res<()> {
    let [Step { guard: None, body: Body::Nodes(nodes), tail: Tail::End }] = plan.root.as_slice() else {
        return Err(stop("image requires unguarded straight-line schedule"));
    };
    if images.len() > crate::lower::MAX_STRUCTURED_IMAGES {
        return Err(stop("structured snapshot image limit"));
    }
    if !nodes.iter().copied().eq(0..graph.nodes.len()) || images.is_empty() {
        return Err(stop("image schedule or binding count"));
    }
    let mut ready: [Option<Ready<'_>>; 256] = [None; 256];
    if super::SampledInputs::center_xy(addr) {
        ready[2..4].fill(Some(coverage.position()));
    }
    let mut masks = [None; 54];
    let mut restricted = None;
    let mut ordinal = 0;
    let mut restored = false;
    let mut overwritten = [false; 2];
    for &site in nodes {
        let i = &graph.nodes[site].inst;
        let [w, z, ..] = i.raw;
        let get = |r: u32| {
            ready.get(r as usize).copied().flatten().ok_or_else(|| {
                stop(super::SampledInputs::unknown(addr, r, "image undefined helper input"))
            })
        };
        match i.name() {
            "S_MOV_B64" => restored |= i.field("SDST") == Some(126),
            "S_MOV_B32" if i.field("SDST") == Some(124) => (),
            "S_WQM_B64" | "S_WAITCNT" | "S_NOP" | "S_INST_PREFETCH" | "S_ENDPGM" => (),
            _ if i.encoding().name == "ENC_SMEM" => (),
            "EXP" => coverage.commit(site)?,
            "IMAGE_SAMPLE" | "IMAGE_SAMPLE_B" => {
                let source = [
                    slot(loads, site, (z >> 16 & 31) * 4, 8)?,
                    slot(loads, site, (z >> 21 & 31) * 4, 4)?,
                ];
                if images.get(ordinal) != Some(&source) {
                    return Err(stop("image frozen binding order or version"));
                }
                ordinal += 1;
                let coords = coordinates(i)?.into_iter().map(get).collect::<Res<Vec<_>>>()?;
                let result = coverage.sample(site, &coords)?;
                let dst = (z >> 8 & 255) as usize;
                let count = (w & 0xf00).count_ones() as usize;
                if graph.nodes.get(site + 1).is_none_or(|n| {
                    n.inst.name() != "S_WAITCNT" || n.inst.raw[0] & 0xc00f != 0
                }) {
                    return Err(stop("image requires immediate VM completion"));
                }
                ready.get_mut(dst..dst + count).ok_or_else(|| stop("image result span"))?.fill(Some(result));
                for v in overwritten.iter_mut().skip(dst).take(count) {
                    *v = true;
                }
            }
            n if restored && (n.starts_with("V_INTERP_") || n.starts_with("V_CMP") || n == "V_CNDMASK_B32") => {
                return Err(stop("image interpolation or mask after restore"));
            }
            n if n.starts_with("V_") && restored => (),
            n if n.starts_with("V_") => {
                let mut inputs = Vec::new();
                let dst = if let Some(effect) = super::predicates::decode(i)? {
                    use super::predicates::Output;
                    for source in effect.words {
                        if source >= 256 {
                            inputs.push(get(source - 256)?);
                        }
                    }
                    if let Some(r) = effect.mask {
                        inputs.push(masks[r as usize / 2].ok_or_else(|| stop("image undefined helper mask"))?);
                    }
                    match effect.output {
                        Output::Mask(r) => {
                            masks[r as usize / 2] = Some(coverage.ready(site, &inputs)?);
                            continue;
                        }
                        Output::Exec => {
                            restricted = Some(coverage.ready(site, &inputs)?);
                            continue;
                        }
                        Output::Vector(v) => v,
                    }
                } else if let Some((dst, sources)) = arithmetic(i) {
                    for source in sources {
                        if source >= 256 {
                            inputs.push(get(source - 256)?);
                        }
                    }
                    dst
                } else {
                    match i.encoding().name {
                    "ENC_VINTRP" => {
                        let d = w >> 18 & 255;
                        let second = n == "V_INTERP_P2_F32";
                        if n != "V_INTERP_MOV_F32" && overwritten[usize::from(second)] {
                            return Err(stop("image center input clobbered"));
                        }
                        if second {
                            inputs.push(get(d)?);
                        }
                        d
                    }
                    fmt @ ("VOP1_VOP_SDWA" | "VOP2_VOP_SDWA") if n != "V_CNDMASK_B32" => {
                        let d = w >> 17 & 255;
                        if z & (1 << 23) == 0 {
                            inputs.push(get(z & 255)?);
                        }
                        if fmt == "VOP2_VOP_SDWA" && z & (1 << 31) == 0 {
                            inputs.push(get(w >> 9 & 255)?);
                        }
                        if z >> 8 & 7 != 6 && z >> 11 & 3 == 2 {
                            inputs.push(get(d)?);
                        }
                        d
                    }
                    "ENC_VOP1" | "VOP1_INST_LITERAL" | "ENC_VOP2" if n != "V_CNDMASK_B32" => {
                        if w & 256 != 0 {
                            inputs.push(get(w & 255)?);
                        }
                        if i.encoding().name == "ENC_VOP2" {
                            inputs.push(get(w >> 9 & 255)?);
                        }
                        w >> 17 & 255
                    }
                                        encoding => return Err(stop(&format!("image helper writer {encoding} {n}"))),
                    }
                };
                if let Some(active) = restricted.take() {
                    inputs.push(active);
                    inputs.push(get(dst)?);
                }
                let dst = dst as usize;
                ready[dst] = Some(coverage.writer(site, &inputs)?);
                if let Some(v) = overwritten.get_mut(dst) {
                    *v = true;
                }
            }
            _ => return Err(stop("image scalar clobber or coverage change")),
        }
    }
    if ordinal != images.len() {
        return Err(stop("image slot count"));
    }
    Ok(())
}