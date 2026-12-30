use super::ngg_lds_payload;
use crate::Inst;
use crate::cfg::{Flow, Graph};

/// One LDS word supplied by entry v5 of wave zero, lane zero. Writer and
/// reader are graph nodes. Every lane of every wave receives the same bits
/// in `destination` at the drain, not necessarily the integer zero.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NggLdsBroadcast {
    pub writer: usize,
    pub reader: usize,
    pub byte: u32,
    pub destination: u8,
}

fn address(i: &Inst, reg: u8) -> bool {
    i.name() == "V_MOV_B32"
        && i.encoding().name == "ENC_VOP1"
        && (i.raw[0] >> 17) as u8 == reg
        && i.raw[0] & 511 == 128
}

/// Conditional on Wave32, a common 512-byte LDS block and unique merged
/// indices starting at zero. The single-wave trace checks reserved fields,
/// wait dependencies and the common barrier. Its seeded EXEC and vertex IDs
/// are not evidence: require explicit full masks on both paths and constant
/// addresses independent of all input VGPRs. Only the store reads entry v5.
/// This proves neither the launch, the validity of that input nor its users.
pub fn ngg_lds_broadcast(graph: &Graph) -> Option<NggLdsBroadcast> {
    let nodes = &graph.nodes;
    let guard = nodes
        .iter()
        .position(|n| n.inst.name() == "S_CBRANCH_SCC1")?;
    let Flow::Branch { taken, fallthrough } = nodes[guard].flow else {
        return None;
    };
    let [mask, addr, write, restore] = nodes.get(fallthrough..taken)? else {
        return None;
    };
    let [base, data, ..] = write.inst.raw[1].to_le_bytes();
    if mask.inst.raw[0] != 0xbefe0481
        || !address(&addr.inst, base)
        || base == 5
        || write.inst.name() != "DS_WRITE_B32"
        || data != 5
        || restore.inst.raw[0] != 0xbefe04c1
    {
        return None;
    }
    let mut full = false;
    for node in &nodes[..guard] {
        let i = &node.inst;
        match i.name() {
            "S_MOV_B64" if i.raw[0] >> 16 & 127 == 126 => full = i.raw[0] == 0xbefe04c1,
            "S_MOV_B64" | "S_MOV_B32" | "S_NOP" | "S_INST_PREFETCH" | "S_BFE_U32" => {}
            _ => return None,
        }
    }
    if !full {
        return None;
    }
    let mut ds = nodes
        .iter()
        .enumerate()
        .filter(|(_, n)| n.inst.encoding().name == "ENC_DS");
    let (writer, _) = ds.next()?;
    let (reader, read) = ds.next()?;
    if ds.next().is_some() || read.inst.name() != "DS_READ_B32" {
        return None;
    }
    let [source, _, _, destination] = read.inst.raw[1].to_le_bytes();
    let mut defined = false;
    for node in nodes.get(taken..reader)? {
        let i = &node.inst;
        match i.name() {
            "V_MOV_B32" if address(i, source) => defined = true,
            "V_MBCNT_LO_U32_B32" if i.raw[0] as u8 != source => {}
            "S_MOV_B64" if i.raw[0] >> 16 & 127 == 126 => return None,
            name if name.starts_with("S_") && matches!(node.flow, Flow::Next(_)) => {}
            _ => return None,
        }
    }
    if !defined {
        return None;
    }
    let events = ngg_lds_payload(graph, 3)?;
    let store = events.first()?;
    (events.len() == 33 && store.node == writer && store.writer_lane == 0).then_some(
        NggLdsBroadcast {
            writer,
            reader,
            byte: store.byte,
            destination,
        },
    )
}
