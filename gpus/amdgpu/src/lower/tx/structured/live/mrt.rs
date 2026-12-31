use super::exits::{Action, Exits};
use super::{Graph, Res, stop};
use crate::cfg::Node;

/// A normalized wait may separate exports. After EXPCNT reaches zero a
/// plain move may reuse an earlier export source. Keep both instructions
/// in place: Facts checks VM and scalar readiness at the actual use, and
/// the emitter captures each output before any later register overwrite.
/// Exits rejects interior entries; sampled_exports checks the EXP subsequence.
pub(super) fn terminal(nodes: &[Node]) -> bool {
    let mut drained = false;
    for node in nodes {
        let i = &node.inst;
        match i.name() {
            "EXP" => {
                if !matches!(i.field("TGT"), Some(0..=8)) || i.field("EN").unwrap_or(0) == 0 {
                    return false;
                }
                drained = false;
            }
            "S_WAITCNT" => drained |= i.raw[0] & 0x70 == 0,
            "V_MOV_B32" if drained => {
                if !matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") {
                    return false;
                }
            }
            _ => return false,
        }
    }
    nodes.last().is_some_and(|n| n.inst.name() == "EXP")
}

pub(super) fn requirements(graph: &Graph, exits: &Exits<'_>, color_format: u32) -> Res<(u32, u32)> {
    let exports: Vec<_> = graph
        .nodes
        .iter()
        .enumerate()
        .filter(|(k, n)| n.inst.name() == "EXP" && exits.action(*k) != Action::Quiet)
        .map(|(_, n)| n.inst)
        .collect();
    let shader_mask = crate::lower::sampled_exports(&exports, color_format)
        .map_err(|reason| stop(&format!("PIX1 terminal outputs: {reason}")))?;
    let depth_format = u32::from(exports.iter().any(|i| i.field("TGT") == Some(8)));
    Ok((shader_mask, depth_format))
}
