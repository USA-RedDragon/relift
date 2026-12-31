use super::{Inst, Isa};
use relift_gpu_amdgpu::Decode;
use relift_gpu_amdgpu::cfg::{
    Definition, Definitions, Graph, Slot,
    vertex_tables::{
        ConstantSource, FetchError, FetchPlan, Field, RowSource, trace_fetches,
        trace_global_fetches,
    },
};
use std::{fmt, ops::Range};

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
pub(super) struct Tables {
    pub(super) count: u32,
    attr: u8,
    desc: u8,
    pub(super) global: Option<(u32, u8, u32)>,
    global_stride: u32,
    global_index: u32,
    global_pointer_offset: u32,
    pub(super) indexed_matrix: bool,
    indexed_constant_words: u32,
    indexed_narrow_mask: u32,
    indexed_constant_dst: u32,
    words: [u32; 4],
    selectors: [u16; 4],
    pub(super) constants: u32,
    ranges: [(u32, u32, u32); 4],
    constant_words: [u32; 4],
}

impl fmt::Display for Tables {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let [x, y, z, w] = self.selectors;
        let (attr, desc) = (self.attr, self.desc);
        let version = if self.global.is_some() {
            3
        } else if self.indexed_matrix {
            4
        } else if self.constant_words.contains(&4) {
            5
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
        if version == 5 {
            let [a, b, c, d] = self.constant_words;
            write!(f, ", .constant_words = {{ {a}, {b}, {c}, {d} }}")?;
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
        if self.indexed_constant_dst != 0 {
            write!(
                f,
                ", .indexed_constant_dst = 0x{:08x}",
                self.indexed_constant_dst
            )?;
        }
        if let Some((slot, channel, rows)) = self.global {
            write!(
                f,
                ", .indexed = 1, .global_slot = {slot}, .global_channel = {channel}, .global_rows = {rows}"
            )?;
            if self.global_stride != 0 {
                write!(f, ", .global_stride = {}", self.global_stride)?;
            }
            if self.global_pointer_offset != 0 {
                write!(
                    f,
                    ", .global_pointer_offset = {}",
                    self.global_pointer_offset
                )?;
            }
            if self.global_index != 0 {
                write!(f, ", .global_index = {}", self.global_index)?;
            }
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
        global_stride: 0,
        global_index: 0,
        global_pointer_offset: 0,
        indexed_matrix,
        indexed_constant_words: 0,
        indexed_narrow_mask: 0,
        indexed_constant_dst: 0,
        words: [0; 4],
        selectors: [0; 4],
        constants: plan.constants.len() as u32,
        ranges: [(0, 0, 0); 4],
        constant_words: [0; 4],
    };
    for (slot, constant) in plan.constants.iter().enumerate() {
        table.constant_words[slot] = constant.words;
        let (kind, root) = match constant.source {
            ConstantSource::Direct => (0, 0),
            ConstantSource::Pointer(offset) if constant.words == 4 => (3, offset),
            ConstantSource::Pointer(offset) if !indexed_matrix && constant.words == 8 => {
                (4, offset)
            }
            ConstantSource::Pointer(offset) => (1, offset),
            ConstantSource::Buffer(offset) => (2, offset),
        };
        table.ranges[slot] = (kind, root, constant.offset);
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

#[derive(Clone, Copy)]
struct ConstantBlock {
    at: usize,
    src: u32,
    dst: u32,
    words: u32,
}

impl ConstantBlock {
    fn moved(self) -> bool {
        self.dst != self.src
    }
}

fn scalar_field(i: &Inst, field: &str) -> Option<u32> {
    let reg = i.field(field)?;
    match field {
        "SBASE" => Some(reg * 2),
        "SRSRC" | "SSAMP" => Some(reg * 4),
        "SDST" | "SDATA" | "SSRC0" | "SSRC1" | "SOFFSET" => Some(reg),
        "SRC0" | "SRC1" | "SRC2" if reg < 106 => Some(reg),
        _ => None,
    }
}

fn sdwa_scalars(i: &Inst) -> impl Iterator<Item = Result<u32, &'static str>> + '_ {
    [("S0", "VSRC0"), ("S1", "VSRC1")]
        .into_iter()
        .filter(|(select, _)| i.encoding().name.contains("SDWA") && i.field(select) == Some(1))
        .map(|(_, src)| i.field(src).ok_or("NGG indexed matrix remap SDWA operand"))
}

fn retained(
    at: usize,
    removed: &[bool],
    fetches: &[relift_gpu_amdgpu::cfg::vertex_tables::Fetch],
    blocks: &[ConstantBlock],
) -> bool {
    !removed[at] && !fetches.iter().any(|f| f.at == at) && !blocks.iter().any(|b| b.at == at)
}

fn scalar_mask(range: Range<u32>) -> u128 {
    let start = range.start.min(104);
    let end = range.end.min(104);
    ((1 << (end - start)) - 1) << start
}

fn place_indexed_blocks(
    graph: &Graph,
    removed: &[bool],
    fetches: &[relift_gpu_amdgpu::cfg::vertex_tables::Fetch],
    blocks: &mut [ConstantBlock],
    first_free: u32,
) -> Result<u32, String> {
    let mut occupied = scalar_mask(0..first_free);
    for b in blocks.iter() {
        occupied |= scalar_mask(b.src..b.src + b.words);
    }
    for (at, node) in graph.nodes.iter().enumerate() {
        if !retained(at, removed, fetches, blocks) {
            continue;
        }
        let i = &node.inst;
        for reg in sdwa_scalars(i) {
            let reg = reg?;
            occupied |= scalar_mask(reg..reg + 1);
        }
        for op in i.op().operands {
            if let Some(reg) = op.field.and_then(|f| scalar_field(i, f)) {
                let width = u32::from(op.bits).div_ceil(32).max(1);
                occupied |= scalar_mask(reg..reg + width);
            }
        }
    }
    if blocks.iter().any(|b| b.words == 4) {
        occupied |= scalar_mask(40..43);
    }
    for width in [16, 8, 4] {
        for b in blocks
            .iter_mut()
            .filter(|b| b.src < first_free && b.words == width)
        {
            let dst = (first_free.next_multiple_of(4)..=104 - width)
                .step_by(4)
                .find(|&reg| occupied & scalar_mask(reg..reg + width) == 0)
                .ok_or("NGG indexed matrix no free constant block range")?;
            b.dst = dst;
            occupied |= scalar_mask(dst..dst + width);
        }
    }
    Ok(blocks
        .iter()
        .enumerate()
        .fold(0, |packed, (slot, b)| packed | (b.dst << (8 * slot))))
}

#[cfg(test)]
pub(super) fn indexed_matrix_rewrites(
    graph: &Graph,
    load: usize,
    removed: &[bool],
    fetches: &[relift_gpu_amdgpu::cfg::vertex_tables::Fetch],
) -> Result<Vec<Option<Inst>>, String> {
    rewrite_indexed_reads(
        graph,
        removed,
        fetches,
        &[ConstantBlock {
            at: load,
            src: 24,
            dst: 32,
            words: 8,
        }],
    )
}

fn rewrite_indexed_reads(
    graph: &Graph,
    removed: &[bool],
    fetches: &[relift_gpu_amdgpu::cfg::vertex_tables::Fetch],
    blocks: &[ConstantBlock],
) -> Result<Vec<Option<Inst>>, String> {
    let defs =
        Definitions::analyze_vertex_matrix(graph).ok_or("NGG indexed matrix remap definitions")?;
    let mut rewritten = vec![None; graph.nodes.len()];
    for (at, node) in graph.nodes.iter().enumerate() {
        if !retained(at, removed, fetches, blocks) {
            continue;
        }
        let i = node.inst;
        let enc = i.encoding().name;
        for reg in sdwa_scalars(&i) {
            let reg = reg?;
            if blocks.iter().copied().filter(|b| b.moved()).any(|b| {
                (b.dst..b.dst + b.words).contains(&reg)
                    || (at > b.at && (b.src..b.src + b.words).contains(&reg))
            }) {
                return Err("NGG indexed matrix remap SDWA scalar reader".into());
            }
        }
        let mut words = i.raw;
        for op in i.op().operands {
            let Some(field) = op.field else { continue };
            let Some(reg) = scalar_field(&i, field) else {
                continue;
            };
            let width = u32::from(op.bits).div_ceil(32).max(1);
            let overlaps = |range: Range<u32>| reg < range.end && range.start < reg + width;
            for b in blocks.iter().copied().filter(|b| b.moved()) {
                if overlaps(b.dst..b.dst + b.words) {
                    return Err("NGG indexed matrix remap target register in use".into());
                }
                let src = b.src..b.src + b.words;
                if at <= b.at || !overlaps(src.clone()) {
                    continue;
                }
                if op.output {
                    return Err("NGG indexed matrix remap source overwritten".into());
                }
                let (word, shift) = match (enc, i.name(), field) {
                    ("ENC_VOP1", "V_MOV_B32", "SRC0")
                    | ("ENC_VOP2", "V_MAC_F32" | "V_MUL_F32", "SRC0") => (0, 0),
                    ("ENC_VOP3", "V_MAC_F32" | "V_MAD_F32", "SRC0") => (1, 0),
                    ("ENC_VOP3", "V_MAC_F32" | "V_MAD_F32", "SRC1") => (1, 9),
                    ("ENC_VOP3", "V_MAD_F32", "SRC2") => (1, 18),
                    _ => return Err("NGG indexed matrix remap other source reader".into()),
                };
                if !op.input
                    || width != 1
                    || !src.contains(&reg)
                    || defs.before(at, Slot::Scalar(reg as u8))
                        != (Definition::Write {
                            node: b.at,
                            word: (reg - b.src) as u8,
                        })
                {
                    return Err("NGG indexed matrix remap source definition".into());
                }
                words[word] = (words[word] & !(511 << shift)) | ((reg - b.src + b.dst) << shift);
            }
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
    let mut global_stride = 0;
    let mut global_index = 0;
    let mut global_pointer_offset = 0;
    let (global, plan) = if users >= 8 && has_global {
        let (rows, plan) = trace_global_fetches(&graph)?;
        let (slot, index) = match rows.source {
            RowSource::Attribute(attr) => (
                plan.fetches
                    .iter()
                    .position(|f| f.at == attr)
                    .ok_or("NGG GLOBAL unproved table attribute")?,
                0,
            ),
            RowSource::Vertex => (0, 1),
            RowSource::Instance => (0, 2),
        };
        global_index = index;
        global_pointer_offset = rows.pointer_offset;
        global_stride = rows.stride;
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
    table.global_stride = global_stride;
    table.global_index = global_index;
    table.global_pointer_offset = global_pointer_offset;
    let mut constant_blocks = Vec::new();
    if table.constant_words.contains(&4)
        && !indexed_matrix
        && (global.is_some()
            || table.constants != 3
            || table.constant_words.iter().filter(|&&n| n == 16).count() != 2)
    {
        return Err("NGG strip constant width or layout".into());
    }
    if indexed_matrix {
        match plan.constants.as_slice() {
            [constant] if matches!(constant.source, ConstantSource::Pointer(_)) => {
                let load = graph.nodes[constant.at].inst;
                let dst = load
                    .field("SDATA")
                    .ok_or("NGG indexed matrix destination")?;
                match (table.count, load.name(), dst) {
                    (_, "S_LOAD_DWORDX16", _) if dst >= 8 + 6 * table.count => {
                        table.indexed_constant_words = 16;
                    }
                    (3, "S_LOAD_DWORDX8", 24) => constant_blocks.push(ConstantBlock {
                        at: constant.at,
                        src: 24,
                        dst: 32,
                        words: 8,
                    }),
                    (_, "S_LOAD_DWORDX8", _) if dst >= 8 + 6 * table.count => {
                        if table.count != 3 {
                            table.indexed_constant_words = 8;
                        }
                    }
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
                        "S_LOAD_DWORDX4" if matches!(block.source, ConstantSource::Pointer(_)) => 4,
                        "S_LOAD_DWORDX8" => 8,
                        "S_LOAD_DWORDX16" => 16,
                        "S_BUFFER_LOAD_DWORDX16"
                            if matches!(block.source, ConstantSource::Buffer(_)) =>
                        {
                            16
                        }
                        _ => return Err("NGG indexed matrix unsupported constant width".into()),
                    };
                    let dst = load
                        .field("SDATA")
                        .ok_or("NGG indexed matrix destination")?;
                    if !matches!(block.source, ConstantSource::Pointer(root) | ConstantSource::Buffer(root) if root < 1 << 20 && root.is_multiple_of(4))
                        || block.offset >= 1 << 20
                        || !block.offset.is_multiple_of(4)
                        || !dst.is_multiple_of(4)
                        || dst + words > 104
                    {
                        return Err("NGG indexed matrix unproved constant block range".into());
                    }
                    let span = scalar_mask(dst..dst + words);
                    if seen & span != 0 {
                        return Err("NGG indexed matrix overlapping constant destinations".into());
                    }
                    seen |= span;
                    constant_blocks.push(ConstantBlock {
                        at: block.at,
                        src: dst,
                        dst,
                        words,
                    });
                    if words == 8 {
                        table.indexed_narrow_mask |= 1 << slot;
                    }
                }
            }
            _ => {
                return Err("NGG indexed matrix requires indirect scalar blocks".into());
            }
        }
    } else if plan
        .constants
        .iter()
        .any(|c| graph.nodes[c.at].inst.name() == "S_LOAD_DWORDX8")
        && !(global.is_none() && table.constants == 1 && table.ranges[0].0 == 4)
    {
        return Err("NGG eight-word scalar block requires indexed matrix".into());
    }
    let mut remove = vec![false; graph.nodes.len()];
    for at in plan.remove {
        *remove.get_mut(at).ok_or("NGG table removal range")? = true;
    }
    let first_free = 8 + 6 * table.count;
    let strip = table.constant_words.contains(&4);
    if !indexed_matrix
        && plan.constants.iter().any(|c| {
            (!strip || c.words == 4)
                && graph.nodes[c.at]
                    .inst
                    .field("SDATA")
                    .is_some_and(|s| s < first_free)
        })
    {
        let mut seen = 0u128;
        for c in &plan.constants {
            let src = graph.nodes[c.at]
                .inst
                .field("SDATA")
                .ok_or("NGG strip destination")?;
            let span = scalar_mask(src..src + c.words);
            if seen & span != 0 || strip && c.words != 4 && src < first_free {
                return Err(if strip {
                    "NGG strip overlapping constant destinations".into()
                } else {
                    "NGG overlapping constant destinations".into()
                });
            }
            seen |= span;
            constant_blocks.push(ConstantBlock {
                at: c.at,
                src,
                dst: src,
                words: c.words,
            });
        }
    }
    if (!indexed_matrix || constant_blocks.len() >= 2)
        && constant_blocks.iter().any(|b| b.src < first_free)
    {
        let packed = place_indexed_blocks(
            &graph,
            &remove,
            &plan.fetches,
            &mut constant_blocks,
            first_free,
        )?;
        if indexed_matrix {
            table.indexed_constant_dst = packed;
        }
    }
    let remapped = constant_blocks
        .iter()
        .any(|b| b.moved())
        .then(|| rewrite_indexed_reads(&graph, &remove, &plan.fetches, &constant_blocks))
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
                "BUFFER_LOAD_FORMAT_X"
                    | "BUFFER_LOAD_FORMAT_XY"
                    | "BUFFER_LOAD_FORMAT_XYZ"
                    | "BUFFER_LOAD_FORMAT_XYZW"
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
            let opcode = match table.constant_words[n] {
                4 => 0xf408_0034,
                8 => 0xf40c_0034,
                16 => 0xf410_0034,
                _ => return Err("NGG normalized constant width".into()),
            };
            let first = opcode
                | constant_blocks
                    .iter()
                    .find(|b| b.at == at)
                    .map_or(i.raw[0] & 0x1fc0, |b| b.dst << 6);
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn strip_relocation_keeps_appendix_and_selector_live() {
        let mut code = vec![0xf408_0600, 0xfa00_0000, 0xbf8c_c07f];
        for reg in (28..104).step_by(4).filter(|&s| s != 40) {
            code.push(0x7e00_0200 | reg);
        }
        code.push(0xbf81_0000);
        let graph = Graph::decode(Isa::Ps5, &code).unwrap();
        let removed = vec![false; graph.nodes.len()];
        let mut blocks = [ConstantBlock {
            at: 0,
            src: 24,
            dst: 24,
            words: 4,
        }];
        let err = place_indexed_blocks(&graph, &removed, &[], &mut blocks, 26).unwrap_err();
        assert_eq!(err, "NGG indexed matrix no free constant block range");
        let code = [
            0xf408_0600,
            0xfa00_0000,
            0xbf8c_c07f,
            0xbe81_0319,
            0xbf81_0000,
        ];
        let graph = Graph::decode(Isa::Ps5, &code).unwrap();
        blocks[0].dst = 28;
        let err = rewrite_indexed_reads(&graph, &[false; 4], &[], &blocks).unwrap_err();
        assert_eq!(err, "NGG indexed matrix remap other source reader");
    }

    #[test]
    fn refuses_unsupported_scalar_reader_of_a_relocated_block() {
        let code = [
            0xf4100400, 0xfa000000, 0xf40c0d00, 0xfa000040, 0xbf8cc07f, 0xbe810313, 0xbf810000,
        ];
        let graph = Graph::decode(Isa::Ps5, &code).unwrap();
        let blocks = [
            ConstantBlock {
                at: 0,
                src: 16,
                dst: 32,
                words: 16,
            },
            ConstantBlock {
                at: 1,
                src: 52,
                dst: 52,
                words: 8,
            },
        ];
        let err = rewrite_indexed_reads(&graph, &[false; 5], &[], &blocks).unwrap_err();
        assert_eq!(err, "NGG indexed matrix remap other source reader");
    }
}
