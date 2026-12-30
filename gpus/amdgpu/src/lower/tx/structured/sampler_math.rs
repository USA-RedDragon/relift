//! A recipe proves the four live words, not the authority to read a byte or
//! sample a texture. Its node and byte ordinals refer to the exact same graph
//! as the checked image proof, without a frozen prefix.

use super::{
    CheckedSite, Graph, Isa, Options, Res, Stage, Tx, WaveSize, image_forms, readcheck, scalar,
    stop,
};
use crate::{Inst, cfg::scalar_writes};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug)]
pub enum SamplerValue {
    Checked {
        site: u32,
        word: u32,
    },
    Scalar {
        inst: Inst,
        output: u32,
        inputs: Vec<(u32, usize)>,
    },
}

#[derive(Debug)]
pub struct SamplerRecipe {
    /// Empty for inline-only construction, otherwise the entire checked byte directory.
    pub sites: Vec<CheckedSite>,
    pub values: Vec<SamplerValue>,
    pub outputs: [usize; 4],
}

const OPS: &[&str] = &[
    "S_MOV_B32",
    "S_MOV_B64",
    "S_MOVK_I32",
    "S_BFM_B32",
    "S_BFM_B64",
    "S_BREV_B32",
    "S_AND_B32",
    "S_OR_B32",
    "S_XOR_B32",
    "S_LSHL_B32",
    "S_LSHR_B32",
    "S_MUL_I32",
    "S_ADD_U32",
    "S_SUB_U32",
];

#[derive(Default)]
struct Node {
    pred: Vec<usize>,
    writes: u128,
    load: Option<(u32, u32)>,
    pending: u128,
}

struct Slice<'a> {
    graph: &'a Graph,
    nodes: Vec<Node>,
    users: u32,
    values: Vec<SamplerValue>,
    known: BTreeMap<(usize, u32), usize>,
}

impl Slice<'_> {
    fn pending(&mut self) -> Res<()> {
        let mut todo = (0..self.nodes.len()).collect::<BTreeSet<_>>();
        while let Some(at) = todo.pop_first() {
            let node = &self.nodes[at];
            let op = &self.graph.nodes[at];
            let mut pending = node.pending;
            if pending & node.writes != 0 {
                return Err(stop("checked sampler pending overwrite"));
            }
            if node.load.is_some() {
                pending |= node.writes;
            } else if op.inst.name() == "S_WAITCNT" && op.inst.raw[0] & 0x3f00 == 0 {
                pending = 0;
            }
            for next in op.flow.successors() {
                let incoming = &mut self.nodes[next].pending;
                if pending & !*incoming != 0 {
                    *incoming |= pending;
                    todo.insert(next);
                }
            }
        }
        Ok(())
    }

    fn definition(&self, at: usize, reg: u32) -> Res<usize> {
        let mask = 1u128 << reg;
        if self.nodes[at].pending & mask != 0 {
            return Err(stop("checked sampler pending operand"));
        }
        let mut todo = vec![at];
        let mut seen = BTreeSet::new();
        let mut found = None;
        while let Some(n) = todo.pop() {
            if !seen.insert(n) {
                continue;
            }
            if n == 0 {
                return Err(stop(if reg < self.users {
                    "checked sampler launch operand"
                } else {
                    "checked sampler unavailable operand"
                }));
            }
            for &p in &self.nodes[n].pred {
                if self.nodes[p].writes & mask == 0 {
                    todo.push(p);
                } else if found.replace(p).is_some_and(|other| other != p) {
                    return Err(stop("checked sampler join"));
                }
            }
        }
        found.ok_or_else(|| stop("checked sampler missing definition"))
    }

    fn word(&mut self, at: usize, reg: u32, depth: usize) -> Res<usize> {
        if depth > 32 || self.values.len() >= 128 {
            return Err(stop("checked sampler cyclic or oversized expression"));
        }
        let d = self.definition(at, reg)?;
        if let Some(&id) = self.known.get(&(d, reg)) {
            return Ok(id);
        }
        let value = if let Some((site, dst)) = self.nodes[d].load {
            SamplerValue::Checked {
                site,
                word: reg - dst,
            }
        } else {
            let inst = self.graph.nodes[d].inst;
            if !OPS.contains(&inst.name()) {
                return Err(stop(&format!(
                    "checked sampler wave or unsupported {}",
                    inst.name()
                )));
            }
            let data = scalar::decode(&inst).ok_or_else(|| stop("checked sampler wave source"))?;
            let mut inputs = Vec::new();
            for src in data.reads {
                match src {
                    0..=105 => inputs.push((src, self.word(d, src, depth + 1)?)),
                    128..=208 | 240..=248 | 255 => (),
                    _ => return Err(stop("checked sampler wave or special operand")),
                }
            }
            SamplerValue::Scalar {
                inst,
                output: reg,
                inputs,
            }
        };
        let id = self.values.len();
        self.values.push(value);
        self.known.insert((d, reg), id);
        Ok(id)
    }
}

impl SamplerRecipe {
    /// Run after any proven quad projection, on exactly the words used for
    /// lowering. Bind only with the same checked site table, no frozen prefix,
    /// and the ordinary participation, descriptor and backing checks.
    pub fn prove(words: &[u32], options: &Options, node: usize) -> Res<Self> {
        if options.stage != Stage::Pixel || options.user_sgprs > 32 {
            return Err(stop("checked sampler launch"));
        }
        let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("checked sampler control"))?;
        let use_inst = graph
            .nodes
            .get(node)
            .ok_or_else(|| stop("checked sampler use"))?
            .inst;
        let first = (use_inst.raw[1] >> 21 & 31) * 4;
        if !image_forms::sampled(use_inst.name())
            || image_forms::samplerless(use_inst.name())
            || first + 4 > 106
        {
            return Err(stop("checked sampler use"));
        }
        let wave = if options.wave64 {
            WaveSize::Wave64
        } else {
            WaveSize::Wave32
        };
        let mut nodes: Vec<Node> = (0..graph.nodes.len()).map(|_| Node::default()).collect();
        let mut loads = Vec::new();
        let mut written = 0u128;
        for (n, op) in graph.nodes.iter().enumerate() {
            for next in op.flow.successors() {
                nodes[next].pred.push(n);
            }
            let i = &op.inst;
            let name = i.name();
            nodes[n].writes = if i.encoding().name == "ENC_SMEM" {
                let (dst, words) = Tx::pixel_snapshot_span(i)?;
                if dst + words > 106 || words > 16 {
                    return Err(stop("checked sampler load span"));
                }
                nodes[n].load = Some((loads.len() as u32, dst));
                loads.push(i);
                ((1u128 << words) - 1) << dst
            } else if image_forms::sampled(name)
                || matches!(name, "S_WQM_B32" | "S_WQM_B64") && i.field("SDST") == Some(126)
            {
                0
            } else if let Some(data) = scalar::decode(i) {
                data.writes
            } else {
                scalar_writes(i, wave)
            };
            written |= nodes[n].writes;
        }
        let mut slice = Slice {
            graph: &graph,
            nodes,
            users: options.user_sgprs,
            values: Vec::new(),
            known: BTreeMap::new(),
        };
        slice.pending()?;
        let mut outputs = [0; 4];
        for (n, output) in outputs.iter_mut().enumerate() {
            *output = slice.word(node, first + n as u32, 0)?;
        }
        let mut sites: Vec<CheckedSite> = Vec::new();
        if slice
            .values
            .iter()
            .any(|v| matches!(v, SamplerValue::Checked { .. }))
        {
            if loads.len() > CheckedSite::LIMIT {
                return Err(stop("checked sampler site limit"));
            }
            for i in loads {
                let (_, site) = readcheck::pointer(i)?;
                if site.root + 2 > options.user_sgprs
                    || sites.first().is_some_and(|s| s.root != site.root)
                    || written & (3u128 << site.root) != 0
                {
                    return Err(stop("checked sampler missing, mixed or overwritten root"));
                }
                sites.push(site);
            }
        }
        Ok(Self {
            sites,
            values: slice.values,
            outputs,
        })
    }
}
