use super::{
    Body, Flow, Graph, Plan, Res, Step, image_forms, image_regions::Control, scalar, stop,
};

use crate::cfg::progress::Bound;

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
pub(super) fn uniform(graph: &Graph) -> Res<Control> {
    let nodes = &graph.nodes;
    let mut start = nodes.len();
    let mut end = 0;
    let mut bypass = 0;
    let mut resources = 0u128;
    for (site, node) in nodes.iter().enumerate() {
        let name = node.inst.name();
        if image_forms::sampled(name) {
            if site < bypass {
                return Err(stop("conditional image loop binding"));
            }
            let z = node.inst.raw[1];
            resources |= 255 << ((z >> 16 & 31) * 4);
            if !image_forms::samplerless(name) {
                resources |= 15 << ((z >> 21 & 31) * 4);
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
            return Err(stop("image loop scalar read needs invariant recipe"));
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
