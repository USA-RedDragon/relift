use super::{Graph, Inst, Region, VCC, WaveSize, induction, regions, scalar_effects};
use crate::cfg::Flow;
use std::collections::BTreeMap;

mod partition;
mod snapshot;
pub(crate) mod turnguard;
pub use snapshot::{Snapshot, snapshot_roots, snapshot_sources};

#[derive(Debug, PartialEq, Eq)]
pub struct Loop {
    pub load: usize,
    pub start: u32,
    pub body_nodes: u64,
}

#[derive(Debug)]
pub struct Plan {
    nodes: u64,
    partitions: BTreeMap<usize, u64>,
    loops: BTreeMap<usize, Loop>,
}

impl Plan {
    /// Straight-line saved-EXEC body lengths by header. Each back edge removes
    /// at least the first active lane, so Wave64 needs at most 63 extra visits.
    pub fn partitions(&self) -> &BTreeMap<usize, u64> {
        &self.partitions
    }

    pub(crate) fn into_loops(self) -> BTreeMap<usize, Loop> {
        self.loops
    }

    pub fn loops(&self) -> &BTreeMap<usize, Loop> {
        &self.loops
    }

    /// Charge every reachable node once, including the final failed tests.
    /// Each successful test adds at most one whole natural loop. Supply all
    /// executing invocations (including padding) and the shader's frozen
    /// 16-word snapshots, keyed by load node with its result at word zero.
    pub fn work(
        &self,
        invocations: u64,
        budget: u64,
        snapshots: &BTreeMap<usize, [u32; 16]>,
    ) -> Result<u64, &'static str> {
        let stop = "loop draw work exceeds budget";
        let mut nodes = self.nodes;
        for &body in self.partitions.values() {
            nodes = nodes
                .checked_add(body.checked_mul(63).ok_or(stop)?)
                .ok_or(stop)?;
        }
        for region in self.loops.values() {
            let bound = snapshots
                .get(&region.load)
                .ok_or("loop full snapshot slot missing")?[0];
            let turns = u64::from(bound.saturating_sub(region.start));
            nodes = nodes
                .checked_add(region.body_nodes.checked_mul(turns).ok_or(stop)?)
                .ok_or(stop)?;
        }
        nodes
            .checked_mul(invocations)
            .filter(|&work| work <= budget)
            .ok_or(stop)
    }
}

fn effects(i: &Inst, wave: WaveSize) -> (u128, bool) {
    if i.name() == "S_BUFFER_LOAD_DWORDX8"
        && let Some(dst) = i.field("SDATA")
        && dst.is_multiple_of(4)
        && dst + 8 <= VCC as u32
    {
        return (255 << dst, false);
    }
    scalar_effects(i, wave)
}

fn structure(graph: &Graph) -> Result<Plan, &'static str> {
    let mut member = vec![false; graph.nodes.len()];
    let mut partitions = BTreeMap::new();
    let loops = regions(graph, WaveSize::Wave64, effects, |region| {
        for (n, used) in member.iter_mut().enumerate() {
            if region.inside(n) && std::mem::replace(used, true) {
                return Err("nested loop");
            }
        }
        if let Some(body) = region.partition()? {
            partitions.insert(region.header, body);
            return Ok(None);
        }
        region.loaded_loop().map(Some)
    })?;
    if loops.is_empty() {
        return Err("no natural loop");
    }
    Ok(Plan {
        nodes: graph.nodes.len() as u64,
        loops: loops
            .into_iter()
            .filter_map(|(n, r)| r.map(|r| (n, r)))
            .collect(),
        partitions,
    })
}

/// Without a snapshot root, keep all limits ahead of every loop.
pub fn analyze(graph: &Graph) -> Result<Plan, &'static str> {
    let plan = structure(graph)?;
    let mut seen = vec![false; graph.nodes.len()];
    let mut todo: Vec<_> = plan
        .loops
        .keys()
        .chain(plan.partitions.keys())
        .copied()
        .collect();
    while let Some(n) = todo.pop() {
        if !std::mem::replace(&mut seen[n], true) {
            todo.extend(graph.nodes[n].flow.successors());
        }
    }
    if plan.loops.values().any(|region| seen[region.load]) {
        return Err("bound load depends on prior loop or independence unproved");
    }
    Ok(plan)
}

impl Region<'_> {
    fn loaded_loop(&self) -> Result<Loop, &'static str> {
        let shape = "requires one SCC0 exit and one unconditional latch";
        if self.nodes.iter().enumerate().any(|(n, node)| {
            self.inside(n)
                && node
                    .flow
                    .successors()
                    .any(|to| to <= n && to != self.header && self.inside(to))
        }) {
            return Err("nested loop or extra back edge");
        }
        let mut exit = None;
        let mut latch = None;
        let mut compare = None;
        let mut guard = None;
        let mut body_nodes = 0;
        for (n, node) in self
            .nodes
            .iter()
            .enumerate()
            .filter(|(n, _)| self.inside(*n))
        {
            body_nodes += 1;
            if self.effects[n].1 {
                compare = (node.inst.name() == "S_CMP_LT_U32").then_some(&node.inst);
            }
            match node.flow {
                Flow::Next(to) if to == n + 1 && self.inside(to) => (),
                Flow::Branch { taken, fallthrough }
                    if node.inst.name() == "S_CBRANCH_SCC0"
                        && !self.inside(taken)
                        && fallthrough == n + 1
                        && self.inside(fallthrough)
                        && exit.is_none() =>
                {
                    exit = Some(n);
                    guard = compare;
                }
                Flow::Jump(to)
                    if node.inst.name() == "S_BRANCH" && to == self.header && latch.is_none() =>
                {
                    latch = Some(n)
                }
                Flow::Branch { taken, fallthrough }
                    if exit.is_some()
                        && matches!(
                            node.inst.name(),
                            "S_CBRANCH_SCC0"
                                | "S_CBRANCH_SCC1"
                                | "S_CBRANCH_VCCZ"
                                | "S_CBRANCH_VCCNZ"
                                | "S_CBRANCH_EXECZ"
                                | "S_CBRANCH_EXECNZ"
                        )
                        && taken > n
                        && self.inside(taken)
                        && fallthrough == n + 1
                        && self.inside(fallthrough) => {}
                Flow::Jump(to)
                    if exit.is_some()
                        && node.inst.name() == "S_BRANCH"
                        && to > n
                        && self.inside(to) => {}
                _ => return Err(shape),
            }
        }
        let exit = exit.ok_or(shape)?;
        let latch = latch.ok_or(shape)?;
        if latch < exit || self.header + body_nodes - 1 != latch {
            return Err(shape);
        }
        let cmp = guard.ok_or("unsigned strict compare unproved")?;
        let reg = |field| {
            cmp.field(field)
                .filter(|&d| d < VCC as u32)
                .map(|d| d as usize)
                .ok_or("ordinary scalar operands required")
        };
        let counter = reg("SSRC0")?;
        let bound = reg("SSRC1")?;
        let mut stepped = false;
        for n in self.header..self.header + body_nodes {
            let writes = self.effects[n].0;
            if writes & (1 << bound) != 0 {
                return Err("bound clobber or unknown effects");
            }
            if writes & (1 << counter) != 0 {
                let i = &self.nodes[n].inst;
                if stepped
                    || n <= exit
                    || i.name() != "S_ADD_I32"
                    || induction::step(i) != Some((counter, 1))
                {
                    return Err("unit step unproved");
                }
                if self.nodes[exit + 1..n]
                    .iter()
                    .any(|node| node.flow.successors().any(|to| to > n))
                {
                    return Err("forward branch bypasses unit step");
                }
                stepped = true;
            }
        }
        if !stepped {
            return Err("unit step unproved");
        }
        let start = self.counter(counter, 1)?.start;
        let first = &self.nodes[self.header].inst;
        let waited = first.name() == "S_WAITCNT" && first.raw[0] & 0x3f00 == 0;
        let Some(induction::Limit::Load(load, 0)) = self.entry_source(bound, waited) else {
            return Err("waited invariant bound load unproved");
        };
        let i = &self.nodes[load].inst;
        if i.name() != "S_BUFFER_LOAD_DWORD" {
            return Err("requires S_BUFFER_LOAD_DWORD");
        }
        Ok(Loop {
            load,
            start,
            body_nodes: body_nodes as u64,
        })
    }
}
