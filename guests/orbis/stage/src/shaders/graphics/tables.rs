use super::{Inst, Isa};
use relift_gpu_amdgpu::Decode;
use relift_gpu_amdgpu::cfg::{
    Definition, Definitions, Graph, Slot,
    vertex_tables::{
        ConstantSource, FetchError, FetchPlan, Field, trace_fetches, trace_global_fetches,
    },
};
use std::fmt;

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
pub(super) struct Tables {
    pub(super) count: u32,
    attr: u8,
    desc: u8,
    pub(super) global: Option<(u32, u8, u32)>,
    pub(super) indexed_matrix: bool,
    indexed_constant_words: u32,
    indexed_narrow_mask: u32,
    words: [u32; 4],
    selectors: [u16; 4],
    pub(super) constants: u32,
    ranges: [(u32, u32, u32); 4],
}

impl fmt::Display for Tables {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let [x, y, z, w] = self.selectors;
        let (attr, desc) = (self.attr, self.desc);
        let version = if self.global.is_some() {
            3
        } else if self.indexed_matrix {
            4
        } else if self.constants != 0 {
            2
        } else {
            1
        };
        write!(
            f,
            "{{ .version = {version}, .attr_pair = {attr}, .desc_pair = {desc}, .count = {}, .attr_word = {{ ",
            self.count
        )?;
        for (i, word) in self.words[..self.count as usize].iter().enumerate() {
            if i != 0 {
                f.write_str(", ")?;
            }
            write!(f, "{word}")?;
        }
        write!(f, " }}, .dst_sel = {{ {x}, {y}, {z}, {w} }}")?;
        if self.constants != 0 {
            write!(f, ", .constant_count = {}, .constant = {{", self.constants)?;
            for &(kind, root, offset) in &self.ranges[..self.constants as usize] {
                write!(f, " {{ {kind}, {root}, {offset} }},")?;
            }
            f.write_str(" }")?;
        }
        if self.indexed_constant_words != 0 {
            write!(
                f,
                ", .indexed_constant_words = {}",
                self.indexed_constant_words
            )?;
        }
        if self.indexed_narrow_mask != 0 {
            write!(f, ", .indexed_narrow_mask = {}", self.indexed_narrow_mask)?;
        }
        if let Some((slot, channel, rows)) = self.global {
            write!(
                f,
                ", .indexed = 1, .global_slot = {slot}, .global_channel = {channel}, .global_rows = {rows}"
            )?;
        } else if self.indexed_matrix {
            f.write_str(", .indexed = 1")?;
        }
        f.write_str(" }")
    }
}

fn check(
    plan: &FetchPlan,
    global: Option<(u32, u8, u32)>,
    indexed_matrix: bool,
) -> Result<Tables, String> {
    let attr = plan.reads.first().ok_or("NGG missing attribute root")?.root;
    let root = plan
        .reads
        .iter()
        .find(|r| r.dynamic.is_some())
        .ok_or("NGG missing descriptor root")?
        .root;
    let count = plan.fetches.len() as u32;
    let attrs = plan.reads.partition_point(|r| r.dynamic.is_none());
    let layout = &plan.reads[..attrs];
    if !(1..=4).contains(&count) || plan.reads.len() != attrs + count as usize {
        return Err("NGG table read count".into());
    }
    let mut table = Tables {
        count,
        attr: attr - 8,
        desc: root - 8,
        global,
        indexed_matrix,
        indexed_constant_words: 0,
        indexed_narrow_mask: 0,
        words: [0; 4],
        selectors: [0; 4],
        constants: plan.constants.len() as u32,
        ranges: [(0, 0, 0); 4],
    };
    for (range, constant) in table.ranges.iter_mut().zip(&plan.constants) {
        let (kind, root) = match constant.source {
            ConstantSource::Direct => (0, 0),
            ConstantSource::Pointer(offset) => (1, offset),
            ConstantSource::Buffer(offset) => (2, offset),
        };
        *range = (kind, root, constant.offset);
    }
    let mut seen = 0;
    for (i, fetch) in plan.fetches.iter().enumerate() {
        let desc = plan
            .reads
            .get(fetch.descriptor_read)
            .ok_or("NGG descriptor table layout")?;
        if fetch.descriptor_read < layout.len()
            || fetch.descriptor_word != 0
            || desc.root != root
            || desc.offset != 0
            || desc.words != 4
        {
            return Err("NGG descriptor table layout".into());
        }
        let base = desc.dynamic.ok_or("NGG missing attribute selector")?;
        let read = layout
            .get(base.read)
            .ok_or("NGG attribute selector origin")?;
        let word = read.offset / 4 + base.word;
        if read.root != attr || base.word >= read.words || word >= count || seen & (1 << word) != 0
        {
            return Err("NGG table attribute word outside count or repeated".into());
        }
        seen |= 1 << word;
        table.words[i] = word;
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
    Ok(table)
}

pub(super) fn indexed_matrix_rewrites(
    graph: &Graph,
    load: usize,
    removed: &[bool],
    fetches: &[relift_gpu_amdgpu::cfg::vertex_tables::Fetch],
) -> Result<Vec<Option<Inst>>, String> {
    const SRC: std::ops::Range<u32> = 24..32;
    const DST: std::ops::Range<u32> = 32..40;
    let defs = Definitions::analyze(graph).ok_or("NGG indexed matrix remap definitions")?;
    let mut rewritten = vec![None; graph.nodes.len()];
    for (at, node) in graph.nodes.iter().enumerate() {
        if at == load || removed[at] || fetches.iter().any(|f| f.at == at) {
            continue;
        }
        let i = node.inst;
        let enc = i.encoding().name;
        if enc.contains("SDWA") {
            for (select, src) in [("S0", "VSRC0"), ("S1", "VSRC1")] {
                if i.field(select) == Some(1) {
                    let reg = i
                        .field(src)
                        .ok_or("NGG indexed matrix remap SDWA operand")?;
                    if DST.contains(&reg) || (at > load && SRC.contains(&reg)) {
                        return Err("NGG indexed matrix remap SDWA scalar reader".into());
                    }
                }
            }
        }
        let mut words = i.raw;
        for op in i.op().operands {
            let Some(field) = op.field else { continue };
            let Some(reg) = i.field(field) else { continue };
            let (reg, scalar) = match field {
                "SBASE" => (reg * 2, true),
                "SRSRC" | "SSAMP" => (reg * 4, true),
                "SDST" | "SDATA" | "SSRC0" | "SSRC1" | "SOFFSET" => (reg, true),
                "SRC0" | "SRC1" | "SRC2" => (reg, reg < 106),
                _ => (reg, false),
            };
            if !scalar {
                continue;
            }
            let width = u32::from(op.bits).div_ceil(32).max(1);
            let overlaps =
                |range: std::ops::Range<u32>| reg < range.end && range.start < reg + width;
            if overlaps(DST) {
                return Err("NGG indexed matrix remap target register in use".into());
            }
            if at <= load || !overlaps(SRC) {
                continue;
            }
            if op.output {
                return Err("NGG indexed matrix remap source overwritten".into());
            }
            let encoding = match (enc, i.name(), field) {
                ("ENC_VOP1", "V_MOV_B32", "SRC0") | ("ENC_VOP2", "V_MAC_F32", "SRC0") => (0, 0),
                ("ENC_VOP3", "V_MAC_F32" | "V_MAD_F32", "SRC0") => (1, 0),
                ("ENC_VOP3", "V_MAC_F32" | "V_MAD_F32", "SRC1") => (1, 9),
                ("ENC_VOP3", "V_MAD_F32", "SRC2") => (1, 18),
                _ => return Err("NGG indexed matrix remap other source reader".into()),
            };
            if !op.input
                || width != 1
                || !SRC.contains(&reg)
                || defs.before(at, Slot::Scalar(reg as u8))
                    != (Definition::Write {
                        node: load,
                        word: (reg - SRC.start) as u8,
                    })
            {
                return Err("NGG indexed matrix remap source definition".into());
            }
            let (word, shift) = encoding;
            words[word] =
                (words[word] & !(511 << shift)) | ((reg - SRC.start + DST.start) << shift);
        }
        if words != i.raw {
            rewritten[at] = Some(
                Isa::Ps5
                    .decode(&words[..i.words()])
                    .map_err(|_| "NGG indexed matrix remapped source")?,
            );
        }
    }
    Ok(rewritten)
}

pub(super) fn normalize(code: &[u32], users: u32) -> Result<(Tables, Vec<Inst>), String> {
    if !(4..=32).contains(&users) {
        return Err("NGG vertex table user count".into());
    }
    let graph = Graph::decode(super::super::OrdinaryLaunch, code)
        .map_err(|e| format!("NGG table graph: {e:?}"))?;
    let has_global = graph
        .nodes
        .iter()
        .any(|n| n.inst.name().starts_with("GLOBAL_"));
    let (global, plan) = if users >= 8 && has_global {
        let (rows, plan) = trace_global_fetches(&graph)?;
        let slot = plan
            .fetches
            .iter()
            .position(|f| f.at == rows.attr)
            .ok_or("NGG GLOBAL unproved table attribute")?;
        (Some((slot as u32, rows.channel, rows.rows)), plan)
    } else {
        let plan = trace_fetches(&graph, 8, users as u8)
            .map_err(|e| {
                if matches!(
                    e,
                    FetchError::ConstantRoot
                        | FetchError::ConstantRange
                        | FetchError::ConstantWait
                        | FetchError::ConstantOverlap
                        | FetchError::ConstantOperand
                ) {
                    format!("NGG constant proof: {e}")
                } else {
                    format!("NGG table proof: {e}")
                }
            })?
            .ok_or("NGG table proof absent")?;
        (None, plan)
    };
    let indexed_matrix = !plan.constants.is_empty()
        && plan
            .reads
            .iter()
            .any(|r| r.dynamic.is_some() && r.root == 12);
    let mut table = check(&plan, global, indexed_matrix)?;
    let remap_load = if indexed_matrix {
        match plan.constants.as_slice() {
            [constant] if constant.source == ConstantSource::Pointer(0) && constant.offset == 0 => {
                let load = graph.nodes[constant.at].inst;
                let dst = load
                    .field("SDATA")
                    .ok_or("NGG indexed matrix destination")?;
                match (table.count, load.name(), dst) {
                    (_, "S_LOAD_DWORDX16", _) if dst >= 8 + 6 * table.count => {
                        table.indexed_constant_words = 16;
                        None
                    }
                    (3, "S_LOAD_DWORDX8", 24) => Some(constant.at),
                    (3, "S_LOAD_DWORDX8", _) if dst >= 8 + 6 * table.count => None,
                    (3, "S_LOAD_DWORDX8", _) => {
                        return Err("NGG indexed matrix remap source range".into());
                    }
                    _ => return Err("NGG indexed matrix unsupported constant block".into()),
                }
            }
            blocks if (2..=4).contains(&blocks.len()) => {
                let mut seen = 0u128;
                for (slot, block) in blocks.iter().enumerate() {
                    let load = graph.nodes[block.at].inst;
                    let words = match load.name() {
                        "S_LOAD_DWORDX8" => 8,
                        "S_LOAD_DWORDX16" => 16,
                        _ => return Err("NGG indexed matrix unsupported constant width".into()),
                    };
                    let dst = load
                        .field("SDATA")
                        .ok_or("NGG indexed matrix destination")?;
                    if !matches!(block.source, ConstantSource::Pointer(root) if root < 1 << 20 && root.is_multiple_of(4))
                        || block.offset >= 1 << 20
                        || !block.offset.is_multiple_of(4)
                        || !dst.is_multiple_of(4)
                        || dst < 8 + 6 * table.count
                        || dst + words > 104
                    {
                        return Err("NGG indexed matrix unproved constant block range".into());
                    }
                    let span = ((1u128 << words) - 1) << dst;
                    if seen & span != 0 {
                        return Err("NGG indexed matrix overlapping constant destinations".into());
                    }
                    seen |= span;
                    if words == 8 {
                        table.indexed_narrow_mask |= 1 << slot;
                    }
                }
                None
            }
            _ => {
                return Err(
                    "NGG indexed matrix requires one indirect scalar block at offset zero".into(),
                );
            }
        }
    } else {
        if plan
            .constants
            .iter()
            .any(|c| graph.nodes[c.at].inst.name() == "S_LOAD_DWORDX8")
        {
            return Err("NGG eight-word scalar block requires indexed matrix".into());
        }
        None
    };
    let mut remove = vec![false; graph.nodes.len()];
    for at in plan.remove {
        *remove.get_mut(at).ok_or("NGG table removal range")? = true;
    }
    let remapped = remap_load
        .map(|load| indexed_matrix_rewrites(&graph, load, &remove, &plan.fetches))
        .transpose()?;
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
        if let Some(index_slot) = plan.fetches.iter().position(|f| f.early_index == Some(at)) {
            let index = i.raw[0] & 255;
            let selector = 8 + 4 * table.count + index_slot as u32;
            for raw in [0xbeea0300 | selector, 0x02001105 | (index << 17)] {
                body.push(
                    Isa::Ps5
                        .decode(&[raw])
                        .map_err(|_| "NGG normalized early index")?,
                );
            }
        } else if plan.fetches.get(slot).is_some_and(|f| f.at == at) {
            if !matches!(
                i.name(),
                "BUFFER_LOAD_FORMAT_XYZ" | "BUFFER_LOAD_FORMAT_XY" | "BUFFER_LOAD_FORMAT_XYZW"
            ) || i.raw[1] & 0x00e00000 != 0
            {
                return Err("NGG table fetch form".into());
            }
            let n = slot as u32;
            let args = (i.raw[1] & 0xffff) | ((2 + n) << 16) | ((8 + 5 * table.count + n) << 24);
            body.push(
                Isa::Ps5
                    .decode(&[i.raw[0], args])
                    .map_err(|_| "NGG normalized fetch")?,
            );
            slot += 1;
        } else if let Some(n) = plan.constants.iter().position(|c| c.at == at) {
            let opcode = if indexed_matrix && i.name() == "S_LOAD_DWORDX8" {
                0xf40c_0034
            } else {
                0xf410_0034
            };
            let first = opcode
                | if remap_load == Some(at) {
                    32 << 6
                } else {
                    i.raw[0] & 0x1fc0
                };
            body.push(
                Isa::Ps5
                    .decode(&[first, 0xfa00_0000 | (64 * n as u32)])
                    .map_err(|_| "NGG normalized constant")?,
            );
        } else if !remove[at] && i.name() != "S_NOP" {
            body.push(remapped.as_ref().and_then(|body| body[at]).unwrap_or(i));
        }
    }
    if slot != table.count as usize {
        return Err("NGG table fetch order".into());
    }
    Ok((table, body))
}
