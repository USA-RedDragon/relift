//! Non-overlapping SCC pretests in a single phase or after the exchange.
use crate::cfg::{Flow, Graph, progress::loaded};

#[derive(Clone, Copy, Debug)]
pub(in crate::lower) struct Guard {
    pub header: usize,
    pub exit: usize,
    pub latch: usize,
    pub root: u8,
    pub bound: u32,
    pub start: u32,
}

impl Guard {
    /// Resource policy, not a guess at the guest's limit.
    pub const TURNS: u32 = 64;
}

pub(super) enum Phase {
    AfterExchange,
    Unit,
}

pub(super) fn check(graph: &Graph, phase: Phase) -> Result<Vec<Guard>, &'static str> {
    let nodes = &graph.nodes;
    let mut backs = Vec::new();
    for (k, node) in nodes.iter().enumerate() {
        for to in node.flow.successors().filter(|&to| to <= k) {
            backs.push((to, k));
        }
    }
    if backs.is_empty() {
        return Ok(Vec::new());
    }
    let stop = "FAST graph backward edge";
    let barrier = nodes.iter().position(|n| n.inst.name() == "S_BARRIER");
    match phase {
        Phase::AfterExchange => {
            let barrier = barrier.ok_or(stop)?;
            if backs.iter().any(|&(h, _)| h <= barrier) {
                return Err(stop);
            }
        }
        Phase::Unit => {
            if barrier.is_some() {
                return Err("FAST unit barrier");
            }
        }
    }
    if backs.len() > 8 {
        return Err(stop);
    }
    let (plan, sources) = loaded::snapshot_roots(graph, &[8, 10]).map_err(|_| stop)?;
    if !plan.partitions().is_empty() || plan.loops().len() != backs.len() {
        return Err(stop);
    }
    let mut guards = Vec::new();
    let mut work = nodes.len() as u64;
    for (header, latch) in backs {
        let region = plan.loops().get(&header).ok_or(stop)?;
        if nodes[latch].flow != Flow::Jump(header)
            || region.body_nodes != (latch + 1 - header) as u64
        {
            return Err(stop);
        }
        let body = &nodes[header..=latch];
        if body.iter().any(|n| {
            matches!(n.inst.name(), "S_BARRIER" | "S_SENDMSG" | "EXP")
                || n.inst.encoding().name == "ENC_DS"
                || n.inst.field("LDS") == Some(1)
                || n.inst.name().contains("STORE")
                || n.inst.name().contains("ATOMIC")
        }) {
            return Err("FAST repeated effect");
        }
        let exit = header
            + body
                .iter()
                .position(|n| n.inst.name() == "S_CBRANCH_SCC0")
                .ok_or(stop)?;
        let root = sources
            .iter()
            .find(|s| s.load.at == region.load)
            .ok_or(stop)?
            .root;
        let bound = nodes[region.load].inst.field("SDATA").ok_or(stop)?;
        work += region.body_nodes * u64::from(Guard::TURNS);
        guards.push(Guard {
            header,
            exit,
            latch,
            root,
            bound,
            start: region.start,
        });
    }
    if work > (1 << 26) / 128 {
        return Err("FAST loop work budget");
    }
    Ok(guards)
}
