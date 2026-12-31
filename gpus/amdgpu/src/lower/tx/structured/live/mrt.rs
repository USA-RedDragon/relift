use super::exits::{Action, Exits};
use super::{Graph, Res, stop};
use crate::cfg::Node;

/// Only the uninterrupted final run may export. Entry into the middle is
/// rejected by Exits; VM, DONE, compression and channels belong to the same
/// export validator as ordinary sampled pixels, including Z before color.
pub(super) fn terminal(nodes: &[Node]) -> bool {
    nodes.iter().all(|n| {
        n.inst.name() == "EXP"
            && matches!(n.inst.field("TGT"), Some(0..=8))
            && n.inst.field("EN").is_some_and(|v| v != 0)
    })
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
