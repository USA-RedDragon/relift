use super::{BTreeMap, Graph, Inst, Plan, WaveSize, effects, structure};
use crate::cfg::vertex_tables::{Constant, ConstantSource};

fn offset(i: &Inst) -> Result<u32, &'static str> {
    let value = i.raw[1] & 0x1ff_ffff;
    if i.raw[0] & 0x3e000 != 0 || i.raw[1] >> 25 != 125 || value >= 1 << 20 || value & 3 != 0 {
        return Err("snapshot offset or controls");
    }
    Ok(value)
}

#[derive(Debug)]
pub struct Snapshot {
    pub root: u8,
    pub load: Constant,
}

struct Prefix<'a> {
    graph: &'a Graph,
    pred: Vec<Vec<usize>>,
    writes: Vec<u128>,
}

impl Prefix<'_> {
    fn check_pending(&self, at: usize, mask: u128) -> Result<(), &'static str> {
        let mut todo = self.pred[at].clone();
        let mut seen = vec![false; self.pred.len()];
        while let Some(n) = todo.pop() {
            if std::mem::replace(&mut seen[n], true) {
                continue;
            }
            let i = &self.graph.nodes[n].inst;
            if i.name() == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0 {
                continue;
            }
            if self.writes[n] & mask != 0
                && (i.field("SDATA").is_some() || self.writes[n] == u128::MAX)
            {
                return Err("pending snapshot destination overlap");
            }
            todo.extend_from_slice(&self.pred[n]);
        }
        Ok(())
    }

    fn descriptor(&self, load: usize, roots: &[u8]) -> Result<Snapshot, &'static str> {
        let stop = "descriptor not loaded from user root";
        let i = &self.graph.nodes[load].inst;
        let base = 2 * i.field("SBASE").ok_or(stop)?;
        if base > 100 || !base.is_multiple_of(4) {
            return Err(stop);
        }
        let mut seen = vec![[false; 2]; self.pred.len()];
        let mut todo = vec![(load, false)];
        let mut descriptor = None;
        while let Some((at, waited)) = todo.pop() {
            if std::mem::replace(&mut seen[at][usize::from(waited)], true) {
                continue;
            }
            if at == 0 {
                return Err(stop);
            }
            for &n in &self.pred[at] {
                let def = &self.graph.nodes[n].inst;
                if self.writes[n] & (15 << base) == 0 {
                    todo.push((
                        n,
                        waited || def.name() == "S_WAITCNT" && def.raw[0] & 0x3f00 == 0,
                    ));
                    continue;
                }
                let words = match def.name() {
                    "S_LOAD_DWORDX4" => 4,
                    "S_LOAD_DWORDX8" => 8,
                    "S_LOAD_DWORDX16" => 16,
                    _ => return Err(stop),
                };
                let dst = def.field("SDATA").ok_or(stop)?;
                if !dst.is_multiple_of(4)
                    || dst + words > 106
                    || base < dst
                    || base + 4 > dst + words
                    || descriptor.replace(n).is_some_and(|other| other != n)
                {
                    return Err(stop);
                }
                if !waited {
                    return Err("descriptor wait unproved");
                }
            }
        }
        let node = descriptor.ok_or(stop)?;
        let def = &self.graph.nodes[node].inst;
        let root = u8::try_from(2 * def.field("SBASE").ok_or(stop)?).map_err(|_| stop)?;
        if !roots.contains(&root) {
            return Err(stop);
        }
        let byte = offset(def)? + (base - def.field("SDATA").ok_or(stop)?) * 4;
        if byte >= 1 << 20 {
            return Err("snapshot descriptor offset");
        }
        self.check_pending(node, self.writes[node])?;
        self.check_pending(load, 1 << i.field("SDATA").ok_or(stop)?)?;
        let mut todo = self.pred[node].clone();
        let mut visited = vec![false; self.pred.len()];
        while let Some(n) = todo.pop() {
            if !std::mem::replace(&mut visited[n], true) {
                if self.writes[n] & (3 << root) != 0 {
                    return Err(stop);
                }
                todo.extend_from_slice(&self.pred[n]);
            }
        }
        Ok(Snapshot {
            root,
            load: Constant {
                at: load,
                source: ConstantSource::Buffer(byte),
                offset: offset(i)?,
                words: 1,
            },
        })
    }
}

/// Trace each load through prior loops to a waited descriptor, never cutting a cyclic
/// predecessor path to infer an entry value. The root is an entry SGPR pair.
pub fn snapshot_sources(graph: &Graph, root: u8) -> Result<(Plan, Vec<Constant>), &'static str> {
    let (plan, sources) = snapshot_roots(graph, &[root])?;
    Ok((plan, sources.into_iter().map(|s| s.load).collect()))
}

/// Each snapshot retains its own entry SGPR pair, even at identical byte offsets.
pub fn snapshot_roots(graph: &Graph, roots: &[u8]) -> Result<(Plan, Vec<Snapshot>), &'static str> {
    sources(graph, roots, structure(graph)?)
}

pub(super) fn sources(
    graph: &Graph,
    roots: &[u8],
    plan: Plan,
) -> Result<(Plan, Vec<Snapshot>), &'static str> {
    if roots.is_empty()
        || roots
            .iter()
            .any(|&root| root > 104 || !root.is_multiple_of(2))
    {
        return Err("snapshot root pair");
    }
    let mut pred = vec![Vec::new(); graph.nodes.len()];
    let mut writes = Vec::with_capacity(graph.nodes.len());
    for (n, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        let mask = match (i.isa, i.name()) {
            (crate::Isa::Ps5, "S_BARRIER" | "S_BITCMP1_B32") => 0,
            _ => effects(i, WaveSize::Wave64).0,
        };
        writes.push(mask);
        for to in node.flow.successors() {
            pred[to].push(n);
        }
    }
    let prefix = Prefix {
        graph,
        pred,
        writes,
    };
    let mut sources = BTreeMap::new();
    for region in plan.loops().values() {
        if let std::collections::btree_map::Entry::Vacant(entry) = sources.entry(region.load) {
            entry.insert(prefix.descriptor(region.load, roots)?);
        }
    }
    Ok((plan, sources.into_values().collect()))
}
