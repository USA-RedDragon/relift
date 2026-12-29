use super::super::{Definition, Definitions, Flow, Graph, Node, Slot, vmem_wait_count};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GlobalRows {
    pub root: usize,
    pub attr: usize,
    pub channel: u8,
    pub rows: u32,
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
    let mut loads = 0;
    for (at, node) in nodes.iter().enumerate() {
        let i = node.inst;
        if i.encoding().name != "ENC_FLAT_GLBL" {
            continue;
        }
        loads += 1;
        if loads > 4
            || i.name() != "GLOBAL_LOAD_DWORDX4"
            || i.field("SEG") != Some(2)
            || i.field("SADDR") != Some(8)
            || i.field("OFFSET") != Some(0)
            || ["LDS", "DLC", "SLC", "GLC"]
                .iter()
                .any(|f| i.field(f) != Some(0))
            || !i.field("VDST").is_some_and(|r| r <= 252)
        {
            return Err(no("load form"));
        }
        let (root, _) = preceding(&d, at, Slot::Scalar(8), "unknown pointer root")?;
        let r = nodes[root].inst;
        if r.raw[0] != 0xf404_0205
            || r.raw[1] != 0xfa00_0000
            || d.before(at, Slot::Scalar(9))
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
        let mad = nodes[m].inst;
        let scale_reg = mad.raw[0] & 511;
        if mad.name() != "V_MADAK_F32" || mad.words() != 2 || scale_reg > 107 {
            return Err(no("unproved row arithmetic"));
        }
        let (s, _) = preceding(&d, m, Slot::Scalar(scale_reg as u8), "unknown row scale")?;
        let constant = nodes[s].inst;
        if constant.name() != "S_MOV_B32" || constant.words() != 2 || constant.raw[0] & 255 != 255 {
            return Err(no("nonliteral row scale"));
        }
        let (attr, channel) = preceding(
            &d,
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
        if let Some(old) = &mut result {
            if (old.root, old.attr, old.channel) != (root, attr, channel) {
                return Err(no("multiple roots or attributes"));
            }
            old.rows = old.rows.max(rows);
        } else {
            result = Some(GlobalRows {
                root,
                attr,
                channel,
                rows,
            });
        }
    }
    result.ok_or_else(|| no("missing row loads"))
}
