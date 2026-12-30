use relift_gpu_amdgpu::cfg::{Graph, progress::loaded, vertex_tables::ConstantSource};
use std::{collections::BTreeMap, fmt};

pub(super) struct Work {
    nodes: u32,
    pub(super) slots: Vec<(u8, u32, u32)>,
    pub(super) terms: Vec<(u32, u32, u32)>,
    words: BTreeMap<usize, u32>,
}

impl Work {
    /// Original load node to the scalar word in the draw's raw appendix.
    /// Use this same lookup for shader reads and work terms, not load order.
    pub(super) fn appendix_word(&self, load: usize) -> Result<u32, &'static str> {
        self.words.get(&load).copied().ok_or("unbound limit")
    }
}

impl fmt::Display for Work {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, ".constant_count = {}, .constant = {{", self.slots.len())?;
        for (_, root, offset) in &self.slots {
            write!(f, " {{ 2, {root}, {offset} }},")?;
        }
        if self.slots.iter().any(|s| s.0 != 0) {
            f.write_str(" }, .constant_pair = {")?;
            for (pair, _, _) in &self.slots {
                write!(f, " {pair},")?;
            }
        }
        write!(
            f,
            " }}, .loop_nodes = {}, .loop_count = {}, .loops = {{",
            self.nodes,
            self.terms.len()
        )?;
        for (slot, start, body) in &self.terms {
            write!(f, " {{ {slot}, {start}, {body} }},")?;
        }
        f.write_str(" }")
    }
}

pub(super) fn bind(graph: &Graph, users: u32) -> Result<Work, &'static str> {
    let (plan, sources) = loaded::snapshot_roots(graph, &[8, 10])?;
    if !plan.partitions().is_empty() {
        return Err("saved EXEC partitions require lane and repeated read proof");
    }
    if !(6..=32).contains(&users) {
        return Err("snapshot requires version 2 user roots");
    }
    if plan.loops().len() > 8 {
        return Err("draw work term capacity");
    }
    let mut work = Work {
        nodes: graph.nodes.len().try_into().map_err(|_| "node overflow")?,
        slots: Vec::new(),
        terms: Vec::new(),
        words: BTreeMap::new(),
    };
    for snapshot in sources {
        let source = snapshot.load;
        let ConstantSource::Buffer(root) = source.source else {
            return Err("snapshot requires buffer descriptor");
        };
        let key = (snapshot.root - 8, root, source.offset);
        let slot = match work.slots.iter().position(|&s| s == key) {
            Some(slot) => slot,
            None if work.slots.len() < 4 => {
                work.slots.push(key);
                work.slots.len() - 1
            }
            None => return Err("full snapshot slot capacity"),
        };
        work.words.insert(source.at, 16 * slot as u32);
    }
    for region in plan.loops().values() {
        let word = work.appendix_word(region.load)?;
        let body = region.body_nodes.try_into().map_err(|_| "body overflow")?;
        work.terms.push((word / 16, region.start, body));
    }
    Ok(work)
}
