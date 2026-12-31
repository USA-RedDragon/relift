use super::super::MaskWidth;
use super::{Res, Tx, stop};
use crate::Inst;

pub(super) fn screen(graph: &super::Graph) -> Res<()> {
    if !graph
        .nodes
        .iter()
        .any(|n| matches!(effect(&n.inst), Some(Effect::Whole)))
    {
        return Ok(());
    }
    for node in &graph.nodes {
        let i = &node.inst;
        let name = i.name();
        if super::super::dpp::present(i) {
            return Err(stop("checked WQM DPP"));
        }
        if name.contains("LANE") && name != super::super::facts::firstlane::NAME
            || name.starts_with("IMAGE_")
            || name.starts_with("DS_")
            || name.contains("STORE")
            || name.contains("ATOMIC")
        {
            return Err(stop(&format!("checked WQM peer or effect {name}")));
        }
    }
    Ok(())
}

pub(in super::super) enum Effect {
    Save(u32),
    Restore(u32),
    Whole,
    Identity,
}

pub(in super::super) fn effect(i: &Inst) -> Option<Effect> {
    let dst = i.raw[0] >> 16 & 127;
    let src = i.raw[0] & 255;
    match i.name() {
        "S_WQM_B32" | "S_WQM_B64" => Some(Effect::Whole),
        "S_MOV_B32" | "S_MOV_B64" => match (dst, src) {
            (126, 126) => Some(Effect::Identity),
            (126, s) => Some(Effect::Restore(s)),
            (d, 126) => Some(Effect::Save(d)),
            _ => None,
        },
        _ => None,
    }
}

pub(super) fn mask_writes(i: &Inst) -> (u128, bool) {
    let (dst, pair, scc) = match i.name() {
        "S_WQM_B32" => (i.field("SDST"), false, true),
        "S_WQM_B64" => (i.field("SDST"), true, true),
        "S_MOV_B32" => (i.field("SDST"), false, false),
        "S_MOV_B64" => (i.field("SDST"), true, false),
        super::super::facts::firstlane::NAME => (i.field("VDST"), false, false),
        _ => return (u128::MAX, true),
    };
    match dst {
        Some(125) => (0, scc),
        Some(d @ (0..=107 | 124 | 126..=127)) if !pair => (1 << d, scc),
        Some(d @ (0..=106 | 126)) if d.is_multiple_of(2) => (3 << d, scc),
        _ => (u128::MAX, true),
    }
}

pub(in super::super) fn check_masks(graph: &super::Graph, wide: bool) -> Res<()> {
    for node in &graph.nodes {
        if let Some(op) = effect(&node.inst) {
            writes(&node.inst, op, wide)?;
        }
    }
    Ok(())
}

pub(super) fn writes(i: &Inst, op: Effect, wide: bool) -> Res<u128> {
    let width = MaskWidth::from_wide(wide);
    if matches!(op, Effect::Whole) {
        if i.name() != width.wqm {
            return Err(stop("checked WQM width"));
        }
        if i.field("SDST") != Some(126) || i.field("SSRC0") != Some(126) {
            return Err(stop("checked WQM source or destination"));
        }
    } else if i.name() != width.mov {
        return Err(stop("checked EXEC width"));
    }
    match op {
        Effect::Save(d) if width.valid(d) => Ok(width.bits << d),
        Effect::Save(_) => Err(stop("checked EXEC destination")),
        Effect::Restore(s) if s >= 106 || !width.valid(s) => Err(stop("checked EXEC source")),
        _ => Ok(0),
    }
}

/// On the peer-free route every executing invocation witnesses a nonempty
/// exact mask. Expanding to quads preserves that witness, so SCC is true.
/// No mask is read as data; only the original lanes can issue or export.
pub(in super::super) fn project(t: &mut Tx, i: &Inst) -> bool {
    let Some(op) = effect(i) else {
        return false;
    };
    if matches!(op, Effect::Whole) {
        let live = t.m.c_bool(true);
        t.set_scc(live);
        return true;
    }
    matches!(op, Effect::Identity)
}
