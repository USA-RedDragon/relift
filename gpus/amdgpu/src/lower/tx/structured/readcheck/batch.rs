use super::{
    CheckedSite, Graph, Options, Proof, Res, Tx, View, build, check, fault, op, ptr, require,
};
use crate::cfg::Flow;

impl CheckedSite {
    /// Same private-attempt contract as `lower_pixel_checked`, except set 1
    /// binding 135 must hold exactly the version word 2 then one zeroed
    /// 12-word request per returned site. Fence before reading any request;
    /// faults override all slots. Validate against the preceding view before
    /// refilling once per batch. Keep the 32-entry and 32-repeat limits.
    pub fn lower_batch_v2(words: &[u32], options: &Options) -> Res<(Vec<u32>, Vec<Self>)> {
        let (module, sites, _) = build(words, options, false, true)?;
        Ok((module, sites))
    }
}

/// Only adjacent loads, already proved to use an immutable root and
/// immediate offsets. No interior entry may bypass the all-hit guard.
pub(super) fn runs(graph: &Graph, proof: &Proof) -> Vec<u32> {
    let mut incoming = vec![0usize; graph.nodes.len()];
    for node in &graph.nodes {
        for next in node.flow.successors() {
            incoming[next] += 1;
        }
    }
    let mut lengths = vec![0; proof.sites.len()];
    let mut head = 0;
    for (n, read) in proof.reads.iter().enumerate() {
        let Some((site, _)) = *read else { continue };
        if n == 0
            || incoming[n] != 1
            || proof.reads[n - 1].is_none()
            || graph.nodes[n - 1].flow != Flow::Next(n)
        {
            head = site as usize;
        }
        lengths[head] += 1;
    }
    lengths
}

pub(super) fn header(t: &mut Tx, request: u32, sites: u32) {
    let len = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[request, 0]);
    let exact = t.testk(op::I_EQUAL, len, 1 + 12 * sites);
    check(t, exact, fault::RESOURCE);
    let p = ptr(t, request, 0);
    let version = t.ld(p);
    let valid = t.testk(op::I_EQUAL, version, 2);
    check(t, valid, fault::RESOURCE);
}

impl View<'_> {
    pub(super) fn batch(&self, t: &mut Tx, start: u32, count: u32) {
        if count == 0 {
            return;
        }
        let mut ready = t.m.c_bool(true);
        for site in start..start + count {
            let (hit, fields) = self.probe(t, site, false);
            ready = t.and_b(ready, hit);
            let [miss, next] = [(); 2].map(|_| t.m.id());
            t.m.emit_void(op::SELECTION_MERGE, &[next, 0]);
            t.m.emit_void(op::BRANCH_CONDITIONAL, &[hit, next, miss]);
            t.m.emit_void(op::LABEL, &[miss]);
            self.report(t, 1 + 12 * site, &fields);
            t.m.emit_void(op::BRANCH, &[next]);
            t.m.emit_void(op::LABEL, &[next]);
        }
        require(t, ready, |_| {});
    }
}
