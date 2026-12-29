use super::{Inst, Isa};
use relift_gpu_amdgpu::Decode;
use relift_gpu_amdgpu::cfg::{
    Graph,
    vertex_tables::{FetchPlan, Field, trace_fetches},
};
use std::fmt;

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
pub(super) struct Tables {
    words: [u32; 3],
    selectors: [u16; 4],
}

impl fmt::Display for Tables {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let [a, b, c] = self.words;
        let [x, y, z, w] = self.selectors;
        write!(
            f,
            "{{ .version = 1, .attr_pair = 2, .desc_pair = 0, .count = 3, .attr_word = {{ {a}, {b}, {c} }}, .dst_sel = {{ {x}, {y}, {z}, {w} }} }}"
        )
    }
}

fn check(plan: &FetchPlan) -> Result<Tables, String> {
    if plan.reads.len() != 5 || plan.fetches.len() != 3 {
        return Err("NGG table read or fetch count".into());
    }
    for (read, (offset, words)) in plan.reads.iter().zip([(0, 2), (8, 1)]) {
        if read.root != 10 || read.offset != offset || read.words != words || read.dynamic.is_some()
        {
            return Err("NGG attribute table layout".into());
        }
    }
    let mut table = Tables {
        words: [0; 3],
        selectors: [0; 4],
    };
    for (i, fetch) in plan.fetches.iter().enumerate() {
        let desc = plan.reads[i + 2];
        if fetch.descriptor_read != i + 2
            || fetch.descriptor_word != 0
            || desc.root != 8
            || desc.offset != 0
            || desc.words != 4
        {
            return Err("NGG descriptor table layout".into());
        }
        let base = desc.dynamic.ok_or("NGG missing attribute selector")?;
        table.words[i] = match (base.read, base.word) {
            (0, w @ 0..=1) => w,
            (1, 0) => 2,
            _ => return Err("NGG attribute selector origin".into()),
        };
        let field = |f: Field, shift, mask, scale| {
            f.read == base.read
                && f.word == base.word
                && (f.shift, f.mask, f.scale, f.bias) == (shift, mask, scale, 0)
        };
        if !field(base, 0, 31, 16)
            || !field(fetch.index, 26, 1, 1)
            || (fetch.equal, fetch.if_true, fetch.if_false) != (0, 5, 8)
            || !fetch.soffset.is_some_and(|f| field(f, 14, 4095, 1))
        {
            return Err("NGG table index or offset".into());
        }
        let r = fetch
            .replacement
            .ok_or("NGG table missing format selection")?;
        if (r.word, r.keep, r.shift) != (3, 0xfff80000, 12)
            || !field(r.format, 7, 127, 1)
            || !field(r.key, 5, 3, 1)
            || r.entries.iter().any(|x| *x > 4095)
            || i > 0 && table.selectors != r.entries
        {
            return Err("NGG table format selection".into());
        }
        table.selectors = r.entries;
    }
    if table.words != [0, 2, 1] {
        return Err("NGG table attribute order".into());
    }
    Ok(table)
}

pub(super) fn normalize(code: &[u32], users: u32) -> Result<(Tables, Vec<Inst>), String> {
    if users != 4 {
        return Err("NGG vertex table user count".into());
    }
    let graph = Graph::decode(Isa::Ps5, code).map_err(|e| format!("NGG table graph: {e:?}"))?;
    let plan = trace_fetches(&graph, 8, 4)
        .map_err(|e| format!("NGG table proof: {e}"))?
        .ok_or("NGG table proof absent")?;
    let table = check(&plan)?;
    let mut remove = vec![false; graph.nodes.len()];
    for at in plan.remove {
        *remove.get_mut(at).ok_or("NGG table removal range")? = true;
    }
    let mut body = Vec::new();
    let mut slot = 0usize;
    for (at, node) in graph.nodes.iter().enumerate() {
        let i = node.inst;
        if !matches!(
            node.flow,
            relift_gpu_amdgpu::cfg::Flow::Next(_) | relift_gpu_amdgpu::cfg::Flow::End
        ) {
            return Err("NGG table requires straight-line code".into());
        }
        if plan.fetches.get(slot).is_some_and(|f| f.at == at) {
            if !matches!(
                i.name(),
                "BUFFER_LOAD_FORMAT_XYZ" | "BUFFER_LOAD_FORMAT_XY" | "BUFFER_LOAD_FORMAT_XYZW"
            ) || i.raw[1] & 0x00e000ff != 0
            {
                return Err("NGG table fetch form".into());
            }
            let n = slot as u32;
            let args = (i.raw[1] & 0xff00) | ((2 + n) << 16) | ((23 + n) << 24);
            body.push(
                Isa::Ps5
                    .decode(&[i.raw[0], args])
                    .map_err(|_| "NGG normalized fetch")?,
            );
            slot += 1;
        } else if !remove[at] && i.name() != "S_NOP" {
            body.push(i);
        }
    }
    if slot != 3 {
        return Err("NGG table fetch order".into());
    }
    Ok((table, body))
}
