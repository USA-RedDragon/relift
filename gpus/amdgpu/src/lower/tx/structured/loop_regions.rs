use super::{
    Body, Flow, Graph, Plan, Res, Step, image_forms, image_regions::Control, scalar, stop,
};

use super::super::discard::retirement::Retirement;
use super::{MaskWidth, WaveSize};
use crate::cfg::progress::Bound;

/// A loop load may reuse its original snapshot word only when all paths
/// execute the same initial read, before any branch or resource use in the
/// loop. The shared discard proof excludes root or index changes; a turn
/// array is not a single immutable read. Both boundaries must be drained.
/// For fully checked reads, the issue guards and fixed-point scalar facts
/// replace the snapshot prefix only when all refills fit in one epoch.
pub(super) fn invariant_reads(
    graph: &Graph,
    p: &[crate::Inst],
    wave: WaveSize,
    issued: Option<usize>,
) -> Res<()> {
    if graph
        .nodes
        .windows(2)
        .any(|pair| pair[0].word + pair[0].inst.words() != pair[1].word)
    {
        return Err(stop("image loop sparse instruction layout"));
    }
    let layout = crate::cfg::Layout::new(p).ok_or_else(|| stop("image loop layout"))?;
    let first = (0..p.len())
        .find(|&k| layout.target(k).is_some())
        .unwrap_or(p.len());
    let head = (0..p.len())
        .filter_map(|k| layout.target(k).filter(|&h| h <= k))
        .min()
        .ok_or_else(|| stop("image loop header"))?;
    let load = |i: &crate::Inst| i.encoding().name == "ENC_SMEM";
    let Some(last) = p.iter().rposition(load).filter(|&k| k >= head.min(first)) else {
        return Ok(());
    };
    if first <= last || last < head || p[head..last].iter().any(|i| image_forms::sampled(i.name()))
    {
        return match issued {
            Some(0..=32) => Ok(()),
            Some(_) => Err(stop("checked loop refill budget")),
            None => Err(stop("image loop scalar read after control or image")),
        };
    }
    let pending = |code: &[crate::Inst]| {
        code.iter()
            .rev()
            .take_while(|i| i.name() != "S_WAITCNT" || i.raw[0] & 0x3f00 != 0)
            .any(load)
    };
    if pending(&p[..head]) || pending(&p[head..first]) {
        return Err(stop("image loop scalar read not drained"));
    }
    if super::super::discard::retirement::snapshot_addresses(p, &layout, wave == WaveSize::Wave64)?
        .is_some()
    {
        return Err(stop("image loop scalar read needs turn array"));
    }
    Ok(())
}

/// The exact lanes have already been restored. Each lane leaves at its first
/// false comparison. Other lanes can still change wave scalars, so the suffix
/// can only pack and export vector data after restoring the saved mask.
/// EXECZ immediately follows CMPX; only a live invocation reaches the
/// fallthrough and back edge. Facts may mark that path full for this lane.
/// Explicit image sites precede the exit, so they execute on the first visit.
pub(super) fn retirement(graph: &Graph, wave: WaveSize) -> Res<Option<Retirement>> {
    let nodes = &graph.nodes;
    let Some(exit) = nodes
        .iter()
        .position(|n| n.inst.name() == "S_CBRANCH_EXECZ")
    else {
        return Ok(None);
    };
    let fail = || stop("image loop quad retirement unproved");
    let Flow::Branch { taken, .. } = nodes[exit].flow else {
        return Err(fail());
    };
    let latch = taken
        .checked_sub(1)
        .filter(|&k| k > exit)
        .ok_or_else(fail)?;
    let head = match nodes[latch].flow {
        Flow::Jump(to) if nodes[latch].inst.name() == "S_BRANCH" => to,
        Flow::Branch { taken: to, .. }
            if matches!(
                nodes[latch].inst.name(),
                "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1"
            ) =>
        {
            to
        }
        _ => return Err(fail()),
    };
    if head == 0 || head >= exit || !nodes[exit - 1].inst.name().starts_with("V_CMPX_") {
        return Err(fail());
    }
    let width = MaskWidth::new(wave);
    let save = &nodes[head - 1].inst;
    let saved = save
        .field("SDST")
        .filter(|&r| r < 106 && width.valid(r))
        .ok_or_else(fail)?;
    let restore = &nodes[taken].inst;
    if save.name() != width.mov
        || save.field("SSRC0") != Some(126)
        || restore.name() != width.mov
        || restore.field("SDST") != Some(126)
        || restore.field("SSRC0") != Some(saved)
        || nodes[..head]
            .iter()
            .any(|n| !matches!(n.flow, Flow::Next(_)))
        || nodes[taken + 1..].iter().any(|n| {
            let i = &n.inst;
            !(matches!(i.name(), "EXP" | "S_ENDPGM")
                || i.name() == "V_CVT_PKRTZ_F16_F32"
                    && i.encoding().name == "ENC_VOP2"
                    && i.raw[0] & 256 != 0)
        })
    {
        return Err(fail());
    }
    let mut resources = 0u128;
    let mut modified = width.bits << saved;
    for (k, node) in nodes.iter().enumerate().take(latch).skip(head) {
        if k == exit || k + 1 == exit {
            continue;
        }
        let i = &node.inst;
        let n = i.name();
        if i.encoding().name == "ENC_SMEM" {
            let (d, count) = super::Tx::pixel_snapshot_span(i)?;
            if ((1u128 << count) - 1) << d & (width.bits << saved) != 0 {
                return Err(fail());
            }
        } else if image_forms::sampled(n) {
            image_forms::explicit(i)?;
            if k > exit {
                return Err(stop("conditional retirement image binding"));
            }
            let z = i.raw[1];
            resources |= 255 << ((z >> 16 & 31) * 4);
            if !image_forms::samplerless(n) {
                resources |= 15 << ((z >> 21 & 31) * 4);
            }
        } else if let Some(data) = scalar::decode(i) {
            modified |= data.writes;
            if data.writes & (width.bits << saved) != 0 {
                return Err(fail());
            }
        } else if !(matches!(n, "S_NOP" | "S_WAITCNT")
            || n.starts_with("V_")
                && !n.starts_with("V_CMP")
                && !n.contains("LANE")
                && !n.starts_with("V_INTERP_")
                && !i.encoding().name.contains("DPP")
                && crate::cfg::scalar_writes(i, wave) == 0)
        {
            return Err(stop(
                "image retirement body needs lane-local register effects",
            ));
        }
    }
    if modified & resources != 0 {
        return Err(stop("image retirement resource version"));
    }
    Ok(Some(Retirement {
        head,
        exit,
        latch,
        saved,
    }))
}

pub(super) fn includes(r: Option<Retirement>, site: usize) -> bool {
    r.is_some_and(|r| (r.head - 1..=r.latch + 1).contains(&site))
}

/// A loaded unit-step bound is monotone in the compared signed or unsigned
/// value. Charge the most expensive endpoint, without reading guest memory.
pub(super) fn maximum(bound: Bound) -> Option<u64> {
    let Bound::Loaded { signed, .. } = bound else {
        return bound.iterations(|_, _| None);
    };
    let [low, high] = if signed {
        [i32::MIN as u32, i32::MAX as u32]
    } else {
        [0, u32::MAX]
    };
    Some(
        bound
            .iterations(|_, _| Some(low))?
            .max(bound.iterations(|_, _| Some(high))?),
    )
}

/// A branch to an image bypasses its lexical predecessor, invalidating any
/// adjacent literal used for a constant offset or fetch level.
pub(super) fn target(graph: &Graph, site: usize) -> bool {
    graph
        .nodes
        .iter()
        .any(|n| matches!(n.flow, Flow::Branch { taken, .. } | Flow::Jump(taken) if taken == site))
}

/// The only live control value is SCC. Facts checks SCC and SGPR provenance
/// at a fixed point, including pending loads and both sides of every join.
/// With no mask transitions or lane transfers, all helpers take the same
/// edge on each visit, even when the sampled coordinates are loop-carried.
pub(super) fn uniform(graph: &Graph, retire: Option<Retirement>, demand: bool) -> Res<Control> {
    let nodes = &graph.nodes;
    let mut start = nodes.len();
    let mut end = 0;
    let mut bypass = 0;
    let mut resources = 0u128;
    for (site, node) in nodes.iter().enumerate() {
        if includes(retire, site) {
            continue;
        }
        let name = node.inst.name();
        if image_forms::sampled(name) {
            if site < bypass {
                return Err(stop("conditional image loop binding"));
            }
            if !demand {
                let z = node.inst.raw[1];
                resources |= 255 << ((z >> 16 & 31) * 4);
                if !image_forms::samplerless(name) {
                    resources |= 15 << ((z >> 21 & 31) * 4);
                }
            }
        }
        let target = match node.flow {
            Flow::Branch { taken, .. } if matches!(name, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") => {
                taken
            }
            Flow::Jump(to) if name == "S_BRANCH" => to,
            Flow::Next(to) if to == site + 1 => continue,
            Flow::End if site + 1 == nodes.len() => continue,
            _ => return Err(stop("image loop quad control unproved")),
        };
        start = start.min(site).min(target);
        end = end.max(site + 1).max(target);
        bypass = bypass.max(target);
    }
    for (site, node) in nodes.iter().enumerate() {
        if includes(retire, site) {
            continue;
        }
        let i = &node.inst;
        let name = i.name();
        if name.starts_with("V_CMPX_")
            || name.contains("SAVEEXEC")
            || name.contains("LANE")
            || matches!(name, "S_ANDN2_B64" | "S_ANDN2_B32")
        {
            return Err(stop("image loop quad mask unproved"));
        }
        if site < start {
            continue;
        }
        if i.encoding().name == "ENC_SMEM" {
            continue;
        }
        if name.starts_with("V_INTERP_") {
            return Err(stop("image loop interpolation lifetime"));
        }
        if site >= end {
            continue;
        }
        if let Some(data) = scalar::decode(i) {
            if data.writes & resources != 0 {
                return Err(stop("image loop resource version"));
            }
        } else if !(matches!(node.flow, Flow::Branch { .. } | Flow::Jump(_))
            || matches!(name, "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH")
            || image_forms::sampled(name)
            || name.starts_with("V_") && !name.starts_with("V_CMP"))
        {
            return Err(stop("image loop helper or scalar effect"));
        }
    }
    Ok(Control {
        guarded: vec![false; nodes.len()],
        masked: vec![false; nodes.len()],
    })
}

/// Bindings follow the order in which the emitter visits static sites, not
/// the number of trips. A reordered region would need explicit site slots.
pub(super) fn ordered(plan: &Plan, count: usize) -> Res<()> {
    let mut next = 0;
    let mut scopes = vec![plan.root.iter()];
    while let Some(scope) = scopes.last_mut() {
        match scope.next() {
            Some(Step {
                body: Body::Nodes(nodes),
                ..
            }) => {
                for &site in nodes {
                    if site != next {
                        return Err(stop("image schedule order"));
                    }
                    next += 1;
                }
            }
            Some(Step {
                body: Body::Loop(header),
                ..
            }) => {
                if scopes.len() > 64 {
                    return Err(stop("image loop nesting depth"));
                }
                scopes.push(plan.loops[header].body.iter());
            }
            None => {
                scopes.pop();
            }
        }
    }
    if next != count {
        return Err(stop("image incomplete schedule"));
    }
    Ok(())
}
