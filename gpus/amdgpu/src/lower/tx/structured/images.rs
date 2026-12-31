use super::coverage::{Coverage, Ready};
use super::image_regions::Bindings;
use super::{Flow, FrozenLoad, Graph, Plan, Res, stop};
use crate::Inst;

#[cfg(test)]
mod tests;

mod descriptors;
use descriptors::Descriptors;

pub(super) fn coordinates(i: &Inst) -> Res<Vec<u32>> {
    Ok(super::image_forms::decode(i)?.regs)
}

pub fn pixel_empty_exec_alu(i: &Inst) -> bool {
    use super::predicates::{Output, decode};
    use crate::table::Kind;
    let mut outputs = i.op().operands.iter().filter(|o| o.output);
    if i.isa != crate::Isa::Ps5
        || !i.name().starts_with("V_")
        || i.name().contains("LANE")
        || i.encoding().name.contains("DPP")
        || !outputs
            .next()
            .is_some_and(|o| o.kind == Kind::Vgpr && o.field == Some("VDST"))
        || outputs.next().is_some()
    {
        return false;
    }
    match decode(i, super::MaskWidth::from_wide(true)) {
        Ok(Some(e)) => e.mask.is_none() && matches!(e.output, Output::Vector(_)),
        Ok(None) => arithmetic(i).is_some(),
        Err(_) => false,
    }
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
            "V_SIN_F32" | "V_COS_F32" | "V_RCP_F32" | "V_RSQ_F32" | "V_SQRT_F32" | "V_LOG_F32"
            | "V_EXP_F32" | "V_FRACT_F32" | "V_CVT_I32_F32" | "V_CVT_U32_F32" | "V_CVT_F32_I32"
            | "V_CVT_F32_U32",
        ) if a >= 256 => Some((d, vec![a])),
        ("ENC_VOP2", _) if acc && a != 255 => Some((d, vec![a, b, 256 + d])),
        (
            "ENC_VOP2",
            "V_LSHLREV_B32" | "V_LSHRREV_B32" | "V_ASHRREV_I32" | "V_AND_B32" | "V_OR_B32"
            | "V_XOR_B32" | "V_ADD_NC_U32" | "V_SUB_NC_U32" | "V_SUBREV_NC_U32",
        ) if a != 255 => Some((d, vec![a, b])),
        ("VOP2_INST_LITERAL", "V_MADMK_F32" | "V_MADAK_F32" | "V_FMAMK_F32" | "V_FMAAK_F32")
            if a != 255 =>
        {
            Some((d, vec![a, b]))
        }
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

/// Only an unconditional load in the straight-line prefix can retire a prior
/// write. The binding walk still checks every intervening sample in order.
pub(super) fn replaces_scalar(graph: &Graph) -> bool {
    let mut written = 0u128;
    for node in &graph.nodes {
        if !matches!(node.flow, Flow::Next(_)) {
            break;
        }
        if let Some(alu) = super::scalar::decode(&node.inst) {
            written |= alu.writes;
        } else if node.inst.encoding().name == "ENC_SMEM"
            && let Ok((dst, words)) = super::Tx::pixel_snapshot_span(&node.inst)
            && written & (((1u128 << words) - 1) << dst) != 0
        {
            return true;
        }
    }
    false
}

pub(super) enum Sources {
    Frozen { reload: bool },
    Checked { users: u32, demand: bool },
}

pub(super) fn prove(
    graph: &Graph,
    plan: &Plan,
    loads: &[FrozenLoad],
    images: &[[u32; 2]],
    coverage: &Coverage<'_>,
    addr: u32,
    sources: Sources,
) -> Res<Bindings> {
    let mut reload = matches!(sources, Sources::Frozen { reload: true });
    let mut bindings = Bindings::schedule(graph, plan)?;
    if images.len() > crate::lower::MAX_STRUCTURED_SITES {
        return Err(stop("structured snapshot site limit"));
    }
    if images.is_empty()
        && graph
            .nodes
            .iter()
            .any(|n| n.inst.encoding().name.contains("MIMG"))
    {
        return Err(stop("image schedule or binding count"));
    }
    if graph
        .nodes
        .iter()
        .zip(&coverage.control.guarded)
        .any(|(n, &guarded)| guarded && super::image_forms::sampled(n.inst.name()))
    {
        for node in &graph.nodes {
            let i = &node.inst;
            if !super::image_forms::sampled(i.name()) {
                continue;
            }
            let [w, z, ..] = i.raw;
            let ordinary = match (i.name(), i.op().opcode) {
                ("IMAGE_SAMPLE", 32) => w & !0xf00 == 0xf080_0008,
                ("IMAGE_SAMPLE", 160) => crate::ps5::sample_160(&i.raw),
                ("IMAGE_SAMPLE_B", 165) => crate::ps5::sample_165(&i.raw),
                _ => false,
            };
            if !ordinary || i.field("DIM") != Some(1) || z >> 26 != 0 || w & 0xf00 == 0 {
                return Err(stop(
                    "guarded bindings require ordinary normalized 2D FP32 samples",
                ));
            }
        }
    }
    let mut ready: [Option<Ready<'_>>; 256] = [None; 256];
    for r in super::SampledInputs::values(addr) {
        ready[r] = Some(coverage.position());
    }
    let mut masks = [None; 108];
    let mut restricted = None;
    let mut bypasses: Vec<(usize, [Option<Ready<'_>>; 256])> = Vec::new();
    let mut descriptors = Descriptors::new();
    if let Sources::Checked { users, .. } = sources {
        descriptors.load(FrozenLoad {
            site: usize::MAX,
            dst: 0,
            words: users,
            offset: super::checkedimage::USER,
            guarded: false,
        });
    }
    let mut arms = Vec::new();
    let mut reads = loads.iter();
    let mut modified = 0u128;
    let loop_writes = if plan.loops.is_empty() {
        0
    } else {
        descriptors::loop_writes(graph, coverage.width.bits == 3)
    };
    let mut restored = false;
    let mut overwritten = [false; 12];
    for (site, node) in graph.nodes.iter().enumerate() {
        while bypasses.last().is_some_and(|(join, _)| site == *join) {
            let (_, before) = bypasses
                .pop()
                .ok_or_else(|| stop("image missing incoming state"))?;
            descriptors.meet(arms.pop().ok_or_else(|| stop("image descriptor join"))?);
            for (value, old) in ready.iter_mut().zip(before) {
                if let (Some(current), Some(prior)) = (value.as_mut(), old) {
                    current.meet(prior);
                } else {
                    *value = None;
                }
            }
        }
        reload &= matches!(node.flow, Flow::Next(_));
        let retiring = super::loop_regions::includes(coverage.retirement, site);
        if retiring
            && node.inst.encoding().name != "ENC_SMEM"
            && !super::image_forms::sampled(node.inst.name())
        {
            continue;
        }
        let i = &node.inst;
        let [w, z, ..] = i.raw;
        let get = |r: u32| {
            ready.get(r as usize).copied().flatten().ok_or_else(|| {
                stop(super::SampledInputs::unknown(
                    addr,
                    r,
                    "image undefined helper input",
                ))
            })
        };
        match i.name() {
            "S_MOV_B64" | "S_XOR_B64" if coverage.control.masked[site] => (),
            "S_AND_SAVEEXEC_B64" if coverage.control.masked[site] => {
                masks[106].ok_or_else(|| stop("image vote missing helper VCC"))?;
                modified |= coverage.width.bits << (w >> 16 & 127);
            }
            n if n.starts_with("V_CMPX_") && coverage.control.masked[site] => {
                if w & 256 != 0 {
                    get(w & 255)?;
                }
                get(w >> 9 & 255)?;
            }
            _ if let Some(mask) = coverage.predicate(site) => {
                masks[mask as usize]
                    .ok_or_else(|| stop("image discard missing helper predicate"))?;
            }
            "S_QUADMASK_B32" | "S_QUADMASK_B64" if coverage.data[site].is_none() => {
                let d = w >> 16 & 127;
                masks[d as usize] = None;
                modified |= coverage.width.bits << d;
            }
            _ if coverage.projected(site) => {
                restored |= !coverage.transition(site)
                    && i.name() == coverage.width.mov
                    && i.field("SDST") == Some(126);
            }
            _ if coverage.restricts(site) => {
                restricted =
                    Some(masks[106].ok_or_else(|| stop("image SAVEEXEC missing helper VCC"))?);
            }
            _ if let Some(step) = coverage.data[site] => {
                modified |= step.writes();
                let [a, b] = step.sources.map(|r| masks[r as usize]);
                let inputs = [
                    a.ok_or_else(|| stop("mask data missing helper source"))?,
                    b.ok_or_else(|| stop("mask data missing helper source"))?,
                ];
                masks[step.dst as usize..(step.dst + step.words) as usize]
                    .fill(Some(coverage.ready(site, &inputs)?));
            }
            _ if let Some(alu) = super::scalar::decode(i) => modified |= alu.writes,
            "S_MOV_B32" if i.field("SDST") == Some(124) => (),
            "S_WAITCNT" | "S_NOP" | "S_INST_PREFETCH" | "S_ENDPGM" => (),
            _ if i.encoding().name == "ENC_SMEM" => {
                if matches!(sources, Sources::Checked { .. }) && reads.len() == 0 {
                    let (dst, words) = super::Tx::pixel_snapshot_span(i)?;
                    if dst + words > 106 && (dst <= 106 || coverage.width.bits == 3) {
                        masks[106] = None;
                    }
                    continue;
                }
                let load = reads
                    .next()
                    .filter(|l| l.site == site)
                    .ok_or_else(|| stop("image descriptor site"))?;
                if reload && !load.guarded {
                    modified &= !(((1u128 << load.words) - 1) << load.dst);
                }
                descriptors.load(*load);
            }
            "S_CMP_EQ_U32" | "S_CMP_LG_U32" => (),
            _ if !plan.loops.is_empty()
                && matches!(node.flow, Flow::Branch { .. } | Flow::Jump(_)) => {}
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                let Flow::Branch { taken, .. } = node.flow else {
                    return Err(stop("image branch encoding"));
                };
                bypasses.push((taken, ready));
                arms.push(descriptors);
            }
            "S_BRANCH" => {
                let Flow::Jump(join) = node.flow else {
                    return Err(stop("image alternative encoding"));
                };
                let (end, other) = bypasses
                    .last_mut()
                    .ok_or_else(|| stop("image alternative state"))?;
                *end = join;
                std::mem::swap(other, &mut ready);
                let prior = arms
                    .last_mut()
                    .ok_or_else(|| stop("image descriptor alternative"))?;
                std::mem::swap(prior, &mut descriptors);
            }
            _ if coverage.checked_vote == Some(site) => (),
            "EXP" if matches!(sources, Sources::Checked { .. }) && i.field("TGT") == Some(9) => (),
            "EXP" => coverage.commit(site)?,
            n if super::image_forms::sampled(n) => {
                let image = (z >> 16 & 31) * 4;
                let sampler = if super::image_forms::samplerless(n) {
                    0
                } else {
                    15u128 << ((z >> 21 & 31) * 4)
                };
                let key = (1 << 31) | site as u32;
                let computed =
                    sampler != 0 && images.get(bindings.len()).is_some_and(|s| s[1] == key);
                let demand = matches!(sources, Sources::Checked { demand: true, .. });
                if computed
                    && !demand
                    && (!plan.loops.is_empty() || retiring || modified & sampler == 0)
                {
                    return Err(stop("computed sampler requires acyclic scalar definition"));
                }
                let split = images.get(bindings.len()).is_some_and(|s| s[0] == key);
                if split && loop_writes & (255 << image) != 0 {
                    return Err(stop("computed image depends on loop write"));
                }
                if !demand
                    && (!split && modified & (255 << image) != 0
                        || !computed && modified & sampler != 0)
                {
                    return Err(stop("image scalar write to frozen resource"));
                }
                let source = [
                    if split {
                        key
                    } else {
                        descriptors.slot(image, 8)?
                    },
                    if super::image_forms::samplerless(n) {
                        u32::MAX
                    } else if computed {
                        key
                    } else {
                        descriptors.slot((z >> 21 & 31) * 4, 4)?
                    },
                ];
                let share = coverage.control.guarded[site] && !demand;
                bindings.sample(site, source, images, share)?;
                if retiring {
                    continue;
                }
                let coords = coordinates(i)?
                    .into_iter()
                    .map(get)
                    .collect::<Res<Vec<_>>>()?;
                let result = coverage.sample(site, &coords)?;
                let dst = (z >> 8 & 255) as usize;
                let count = super::image_forms::result_words(i) as usize;
                ready
                    .get_mut(dst..dst + count)
                    .ok_or_else(|| stop("image result span"))?
                    .fill(Some(result));
                for v in overwritten.iter_mut().skip(dst).take(count) {
                    *v = true;
                }
            }
            n if restored
                && (n.starts_with("V_INTERP_")
                    || n.starts_with("V_CMP")
                    || n == "V_CNDMASK_B32") =>
            {
                return Err(stop("image interpolation or mask after restore"));
            }
            n if n.starts_with("V_") && restored => (),
            n if n.starts_with("V_") => {
                let mut inputs = Vec::new();
                let dst = if let Some(effect) = super::predicates::decode(i, coverage.width)? {
                    use super::predicates::Output;
                    for source in effect.words {
                        if source >= 256 {
                            inputs.push(get(source - 256)?);
                        }
                    }
                    if let Some(r) = effect.mask {
                        inputs.push(
                            masks[r as usize].ok_or_else(|| stop("image undefined helper mask"))?,
                        );
                    }
                    if coverage.control.guarded[site] && !matches!(effect.output, Output::Vector(_))
                    {
                        return Err(stop("guarded image predicate write"));
                    }
                    match effect.output {
                        Output::Mask(r) => {
                            let words = coverage.width.bits.count_ones();
                            masks[r as usize..(r + words) as usize]
                                .fill(Some(coverage.ready(site, &inputs)?));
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
                        "ENC_VOP3" if n.starts_with("V_INTERP_") => {
                            let d = w & 255;
                            if overwritten.get((z >> 9 & 255) as usize) != Some(&false) {
                                return Err(stop("FP16 interpolation input clobbered"));
                            }
                            if n != "V_INTERP_P1LL_F16" {
                                inputs.push(get(z >> 18 & 255)?);
                            }
                            if n == "V_INTERP_P2_F16"
                                && let Some(old) = ready[d as usize]
                            {
                                inputs.push(old);
                            }
                            d
                        }
                        "ENC_VINTRP" => {
                            let d = w >> 18 & 255;
                            let second = n == "V_INTERP_P2_F32";
                            if n != "V_INTERP_MOV_F32"
                                && overwritten.get((w & 255) as usize) != Some(&false)
                            {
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
                        encoding => {
                            return Err(stop(&format!("image helper writer {encoding} {n}")));
                        }
                    }
                };
                if let Some(active) = restricted.take() {
                    inputs.push(active);
                    inputs.push(get(dst)?);
                } else if coverage.control.masked[site] {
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
    bindings.complete(images.len())
}
