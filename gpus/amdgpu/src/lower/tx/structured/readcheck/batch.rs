use super::{
    CheckedSite, Graph, Options, Proof, Res, Tx, View, build, check, fault, lower_pixel_checked,
    op, ptr, require, stop,
};
use crate::cfg::Flow;

const MAX_RUNS: usize = 32;
const _: () = assert!(CheckedSite::BATCH_LIMIT <= ((u32::MAX - 5) / 28) as usize);

impl CheckedSite {
    /// Use v1 whenever it fits. Only larger direct tables can use v2 here.
    pub fn lower_catalog(words: &[u32], options: &Options) -> Res<(Vec<u32>, Vec<Self>)> {
        match lower_pixel_checked(words, options) {
            Err(e) if e == stop("checked site limit") => Self::lower_batch_v2(words, options),
            result => result,
        }
    }

    /// Same private-attempt contract as `lower_pixel_checked`, except set 1
    /// binding 135 must hold exactly the version word 2 then one zeroed
    /// 12-word request per returned site. Fence before reading any request;
    /// faults override all slots. Validate against the preceding view before
    /// refilling all misses together. Retain every answer until epoch change.
    pub fn lower_batch_v2(words: &[u32], options: &Options) -> Res<(Vec<u32>, Vec<Self>)> {
        let (module, sites, _) = build(words, options, super::Directory::Absent, true, None)?;
        Ok((module, sites))
    }
}

/// Only adjacent loads with no dependencies within the run. No interior
/// entry may bypass the all-hit guard.
/// Each successful refill resolves at least one whole run for this epoch.
pub(super) fn runs(graph: &Graph, proof: &Proof) -> Res<Vec<u32>> {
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
            || proof.recipes.get(site as usize).is_some_and(|read| {
                [read.source, read.delta]
                    .into_iter()
                    .flatten()
                    .any(|(p, _)| p as usize > head)
            })
        {
            head = site as usize;
        }
        lengths[head] += 1;
    }
    if lengths.iter().filter(|&&len| len != 0).count() > MAX_RUNS {
        return Err(stop("checked batch run limit"));
    }
    Ok(lengths)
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
