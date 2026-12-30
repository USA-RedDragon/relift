use super::super::{Definition, Definitions, Flow, Graph, Node, Slot, vmem_wait_count};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum RowSource {
    Attribute(usize),
    Vertex,
    Instance,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GlobalRows {
    pub root: usize,
    pub pointer_offset: u32,
    pub source: RowSource,
    pub channel: u8,
    pub rows: u32,
    pub stride: u32,
}

fn no(name: &str) -> String {
    format!("NGG GLOBAL {name}")
}

fn preceding(d: &Definitions, at: usize, slot: Slot, name: &str) -> Result<(usize, u8), String> {
    match d.before(at, slot) {
        Definition::Write { node, word } if node < at => Ok((node, word)),
        _ => Err(no(name)),
    }
}

fn waited(after_load: &[Node]) -> bool {
    let mut pending = 1;
    for node in after_load {
        let i = &node.inst;
        if i.name().starts_with("BUFFER_LOAD_FORMAT_") || i.name() == "GLOBAL_LOAD_DWORDX4" {
            pending += 1;
        } else if vmem_wait_count(i).is_some_and(|vm| vm < pending) {
            return true;
        }
    }
    false
}

fn unsigned_row(
    nodes: &[Node],
    d: &Definitions,
    at: usize,
) -> Result<(RowSource, u32, u32), String> {
    let add = nodes[at].inst;
    let bias = match add.raw[0] & 511 {
        128 => 0.0,
        240 => 0.5,
        242 => 1.0,
        244 => 2.0,
        246 => 4.0,
        255 if add.words() == 2 => f32::from_bits(add.raw[1]),
        _ => return Err(no("unproved row bias")),
    };
    if !matches!(add.encoding().name, "ENC_VOP2" | "VOP2_INST_LITERAL")
        || !(0.0..1024.0).contains(&bias)
    {
        return Err(no("unproved row add"));
    }
    let (cv, _) = preceding(d, at, Slot::Vector((add.raw[0] >> 9) as u8), "row input")?;
    let convert = nodes[cv].inst;
    if convert.name() != "V_CVT_F32_U32" || convert.words() != 1 || convert.raw[0] & 511 < 256 {
        return Err(no("unproved unsigned row conversion"));
    }
    let mut from = cv;
    let mut reg = convert.raw[0] as u8;
    let mut factor = 1;
    let mut offset = 0;
    loop {
        if d.before(from, Slot::Vector(reg)) == Definition::Entry && matches!(reg, 5 | 8) {
            let source = if reg == 5 {
                RowSource::Vertex
            } else {
                RowSource::Instance
            };
            let first = (offset as f32 + bias) as u32;
            if first >= 1024
                || (1..=(1023 - first) / factor)
                    .any(|x| ((x * factor + offset) as f32 + bias) as u32 != x * factor + first)
            {
                return Err(no("non-affine or out-of-range row bias"));
            }
            return Ok((source, first + 1, factor));
        }
        let (at, channel) = preceding(d, from, Slot::Vector(reg), "unknown row stride")?;
        let inst = nodes[at].inst;
        let w = inst.raw[0];
        let (source, scale, extra) = match inst.name() {
            "BUFFER_LOAD_FORMAT_X" => {
                if channel != 0 || !waited(&nodes[at + 1..from]) {
                    return Err(no("unproved attribute source or wait"));
                }
                let first = (offset as f32 + bias) as u32;
                if first >= 1024
                    || (1..=255)
                        .any(|x| ((x * factor + offset) as f32 + bias) as u32 != x * factor + first)
                {
                    return Err(no("non-affine or out-of-range row bias"));
                }
                return Ok((RowSource::Attribute(at), first + 1, factor));
            }
            "V_LSHLREV_B32" if inst.words() == 1 && (129..=132).contains(&(w & 511)) => {
                ((w >> 9) as u8, 1 << (w & 31), 0)
            }
            "V_ADD_NC_U32" if inst.words() == 1 && (128..=192).contains(&(w & 511)) => {
                ((w >> 9) as u8, 1, (w & 511) - 128)
            }
            "V_LSHL_ADD_U32"
                if inst.encoding().name == "ENC_VOP3"
                    && w & 0xff00 == 0
                    && inst.raw[1] >> 27 == 0
                    && inst.raw[1] & 511 >= 256
                    && matches!(inst.field("SRC1"), Some(129..=131)) =>
            {
                let src = inst.raw[1] & 511;
                let scale = 1 << ((inst.raw[1] >> 9) & 31);
                match inst.raw[1] >> 18 {
                    x if x == src => (src as u8, scale + 1, 0),
                    x @ 128..=192 => (src as u8, scale, x - 128),
                    _ => return Err(no("unproved row stride addend")),
                }
            }
            _ => return Err(no("unproved row stride")),
        };
        offset += factor * extra;
        factor *= scale;
        if factor > 64 || offset >= 1024 {
            return Err(no("unbounded row stride"));
        }
        reg = source;
        from = at;
    }
}

fn normalized_row(nodes: &[Node], d: &Definitions, m: usize) -> Result<(usize, u8, u32), String> {
    let mad = nodes[m].inst;
    let scale_reg = mad.raw[0] & 511;
    if mad.name() != "V_MADAK_F32" || mad.words() != 2 || scale_reg > 107 {
        return Err(no("unproved row arithmetic"));
    }
    let (s, _) = preceding(d, m, Slot::Scalar(scale_reg as u8), "unknown row scale")?;
    let constant = nodes[s].inst;
    if constant.name() != "S_MOV_B32" || constant.words() != 2 || constant.raw[0] & 255 != 255 {
        return Err(no("nonliteral row scale"));
    }
    let (attr, channel) = preceding(
        d,
        m,
        Slot::Vector((mad.raw[0] >> 9) as u8),
        "unknown attribute",
    )?;
    if !nodes[attr].inst.name().starts_with("BUFFER_LOAD_FORMAT_")
        || channel > 3
        || !waited(&nodes[attr + 1..m])
    {
        return Err(no("unproved attribute source or wait"));
    }
    let scale = f32::from_bits(constant.raw[1]);
    let bias = f32::from_bits(mad.raw[1]);
    let hi = scale + bias;
    if !scale.is_finite()
        || scale < 0.0
        || !bias.is_finite()
        || !hi.is_finite()
        || !(-4096.0..4096.0).contains(&bias)
        || !(0.0..4096.0).contains(&hi)
    {
        return Err(no("unbounded row arithmetic"));
    }
    let rows = hi as u32 + 1;
    Ok((attr, channel, rows))
}

pub fn trace_global_rows(g: &Graph) -> Result<GlobalRows, String> {
    let nodes = &g.nodes;
    if !nodes.iter().enumerate().all(|(n, node)| {
        node.flow
            == if n + 1 == nodes.len() {
                Flow::End
            } else {
                Flow::Next(n + 1)
            }
    }) {
        return Err(no("requires straight-line code"));
    }
    let d = Definitions::analyze_global_rows(g).ok_or_else(|| no("definitions unavailable"))?;
    let mut result: Option<GlobalRows> = None;
    for (at, node) in nodes.iter().enumerate() {
        let i = node.inst;
        if i.encoding().name != "ENC_FLAT_GLBL" {
            continue;
        }
        let pair = i.field("SADDR").ok_or_else(|| no("load form"))?;
        if i.name() != "GLOBAL_LOAD_DWORDX4"
            || i.field("SEG") != Some(2)
            || pair > 102
            || !pair.is_multiple_of(2)
            || i.field("OFFSET") != Some(0)
            || ["LDS", "DLC", "SLC", "GLC"]
                .iter()
                .any(|f| i.field(f) != Some(0))
            || !i.field("VDST").is_some_and(|r| r <= 252)
        {
            return Err(no("load form"));
        }
        let (root, _) = preceding(&d, at, Slot::Scalar(pair as u8), "unknown pointer root")?;
        let r = nodes[root].inst;
        if r.raw[0] != (0xf404_0005 | (pair << 6))
            || r.raw[1] & !0x000f_fffc != 0xfa00_0000
            || d.before(at, Slot::Scalar(pair as u8 + 1))
                != (Definition::Write {
                    node: root,
                    word: 1,
                })
            || [10, 11]
                .iter()
                .any(|&r| d.before(root, Slot::Scalar(r)) != Definition::Entry)
            || !nodes[root + 1..at]
                .iter()
                .any(|n| n.inst.name() == "S_WAITCNT" && n.inst.raw[0] & 0x3f00 == 0)
        {
            return Err(no("root or root wait"));
        }
        let addr = i.field("ADDR").ok_or_else(|| no("address register"))? as u8;
        let (sh, _) = preceding(&d, at, Slot::Vector(addr), "unknown byte offset")?;
        let shift = nodes[sh].inst;
        if shift.name() != "V_LSHLREV_B32" || shift.words() != 1 || shift.raw[0] & 511 != 132 {
            return Err(no("unproved row shift"));
        }
        let (cv, _) = preceding(
            &d,
            sh,
            Slot::Vector((shift.raw[0] >> 9) as u8),
            "unknown row index",
        )?;
        let convert = nodes[cv].inst;
        let cv_src = convert.raw[0] & 511;
        if convert.name() != "V_CVT_I32_F32" || convert.words() != 1 || cv_src < 256 {
            return Err(no("unproved signed row conversion"));
        }
        let (m, _) = preceding(
            &d,
            cv,
            Slot::Vector(cv_src as u8),
            "unknown row calculation",
        )?;
        let (source, channel, rows, stride) = if nodes[m].inst.name() == "V_ADD_F32" {
            let (attr, rows, stride) = unsigned_row(nodes, &d, m)?;
            (attr, 0, rows, stride)
        } else {
            let (attr, channel, rows) = normalized_row(nodes, &d, m)?;
            (RowSource::Attribute(attr), channel, rows, 0)
        };
        if let Some(old) = &mut result {
            if (old.root, old.source, old.channel) != (root, source, channel) {
                return Err(no("multiple roots or attributes"));
            }
            if old.stride != stride {
                return Err(no("inconsistent row stride"));
            }
            old.rows = old.rows.max(rows);
        } else {
            result = Some(GlobalRows {
                root,
                pointer_offset: r.raw[1] & 0x000f_fffc,
                source,
                channel,
                rows,
                stride,
            });
        }
    }
    result.ok_or_else(|| no("missing row loads"))
}
