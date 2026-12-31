//! Invocation-local loop control for a lane-separable PIX1 fragment.

use super::super::{Flow, Graph, Isa, Res, Tx, WaveSize, first_key, op, project_keys, stop};
use crate::lower::tx::fast_scalar;

#[cfg(test)]
mod tests;

/// Erase only certified disjoint integer-key partitions. In the direct
/// AND_SAVEEXEC form the VCC compare is already restricted to incoming EXEC.
/// Thus saved & !VCC equals saved & !EXEC provided the selected mask survives
/// intact. Normalize that operand provisionally, then require a direct split
/// ending at precisely each rewritten instruction. The split proof excludes
/// writes to the key and both masks, nonlocal effects, and observable final
/// leader, VCC, saved remainder or SCC in the continuation. The register-only
/// projector also excludes scalar arithmetic, memory and derivatives.
///
/// Every participating pixel belongs to exactly one selected group. Its
/// leader's key is its own key, so no host subgroup election is needed.
/// Rebuild all control, definitions, waits and coverage on the returned graph.
pub(super) fn project(graph: &Graph, words: &[u32], wave: WaveSize) -> Res<Option<Graph>> {
    let first = |g: &Graph| {
        g.nodes
            .iter()
            .any(|node| node.inst.name() == "V_READFIRSTLANE_B32")
    };
    if !first(graph) {
        return Ok(None);
    }
    let invalid = || stop("live key graph mismatch");
    let decoded = Graph::decode(Isa::Ps5, words).map_err(|_| invalid())?;
    if graph.nodes.len() != decoded.nodes.len()
        || graph
            .nodes
            .iter()
            .zip(&decoded.nodes)
            .any(|(a, b)| a.word != b.word || a.flow != b.flow || a.inst != b.inst)
    {
        return Err(invalid());
    }
    let mut normalized = words.to_vec();
    let mut heads = Vec::new();
    for (index, remove) in graph.nodes.iter().enumerate() {
        let Some(latch) = graph.nodes.get(index + 1) else {
            break;
        };
        let Flow::Branch { taken, .. } = latch.flow else {
            continue;
        };
        let i = &remove.inst;
        if taken < index
            && graph.nodes[taken].inst.name() == "V_READFIRSTLANE_B32"
            && matches!(i.name(), "S_ANDN2_B32" | "S_ANDN2_B64")
            && i.field("SDST") == Some(126)
            && i.field("SSRC1") == Some(106)
        {
            normalized[remove.word] = (i.raw[0] & !0xff00) | (126 << 8);
            heads.push((taken, index + 1));
        }
    }
    let proof = Graph::decode(Isa::Ps5, &normalized).map_err(|_| invalid())?;
    if !heads.is_empty() {
        let splits = first_key::prove(&proof, wave);
        for (head, latch) in heads {
            if !matches!(splits.get(&head), Some(Ok(s)) if s.latch == latch) {
                return Err(stop("live key saved VCC unproved"));
            }
        }
    }
    let projected = project_keys(&proof, &normalized, wave)?.ok_or_else(invalid)?;
    if first(&projected) {
        return Err(stop("live key outside partition"));
    }
    Ok(Some(projected))
}

/// The caller initializes one fuel and one fault Function variable per
/// invocation, not per region. The body emits a terminated scope targeting
/// (continue, merge). Report emits the private fault publication, not a
/// terminator. No demotion before reporting and no peer dependence across
/// divergent exits are permitted. Helpers execute the same healthy body.
pub(super) fn emit(
    t: &mut Tx,
    fuel: u32,
    fault: u32,
    report: impl FnOnce(&mut Tx, u32),
    body: impl FnOnce(&mut Tx, u32, u32) -> Res<()>,
) -> Res<()> {
    let [head, check, abort, run, again, done] = [(); 6].map(|_| t.m.id());
    t.m.emit_void(op::BRANCH, &[head]);
    t.m.emit_void(op::LABEL, &[head]);
    t.m.emit_void(op::LOOP_MERGE, &[done, again, 0]);
    t.m.emit_void(op::BRANCH, &[check]);
    t.m.emit_void(op::LABEL, &[check]);
    let left = t.ld(fuel);
    let empty = t.testk(op::I_EQUAL, left, 0);
    fast_scalar::reject(t, fault, empty, 1 << 31);
    let reason = t.ld(fault);
    let failed = t.nz(reason);
    t.m.emit_void(op::SELECTION_MERGE, &[run, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[failed, abort, run]);
    t.m.emit_void(op::LABEL, &[abort]);
    let helper = t.helper_invocation();
    let inactive = t.m.emit(op::LOAD, t.boolt, &[helper]);
    let real = t.not_b(inactive);
    t.guarded(real, |t| report(t, fault));
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::LABEL, &[run]);
    let remaining = t.opk(op::I_SUB, left, 1);
    t.st(fuel, remaining);
    body(t, again, done)?;
    t.m.emit_void(op::LABEL, &[again]);
    t.m.emit_void(op::BRANCH, &[head]);
    t.m.emit_void(op::LABEL, &[done]);
    Ok(())
}
