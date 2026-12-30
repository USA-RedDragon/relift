use super::{Graph, Res, stop};

pub(super) fn prove(graph: &Graph, format: u32) -> Res<()> {
    let exports: Vec<_> = graph
        .nodes
        .iter()
        .filter(|node| node.inst.name() == "EXP")
        .map(|node| node.inst)
        .collect();
    crate::lower::sampled_exports(&exports, format).map_err(|reason| stop(&reason))?;
    Ok(())
}

pub(super) fn packed(format: u32) -> bool {
    (0..8).any(|target| format >> (4 * target) & 15 == 4)
}
