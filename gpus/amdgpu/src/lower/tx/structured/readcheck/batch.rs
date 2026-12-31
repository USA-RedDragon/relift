use super::{
    CheckedSite, Graph, Options, Proof, Res, Tx, View, build, check, fault, lower_pixel_checked,
    op, ptr, require, stop,
};
use crate::cfg::Flow;

const MAX_CHAIN: usize = 32;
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
        let (module, sites, _) = build(words, options, super::Directory::Absent, true, None, None)?;
        Ok((module, sites))
    }
}

/// Only adjacent loads with no dependencies within the run. No interior
/// entry may bypass the all-hit guard.
/// Each successful refill resolves at least one whole run for this epoch.
pub(super) fn runs(graph: &Graph, proof: &Proof, dependencies: &[Vec<u32>]) -> Res<Vec<u32>> {
    let mut incoming = vec![0usize; graph.nodes.len()];
    for node in &graph.nodes {
        for next in node.flow.successors() {
            incoming[next] += 1;
        }
    }
    let parents = |site: usize| {
        dependencies.get(site).into_iter().flatten().copied().chain(
            proof.recipes.get(site).into_iter().flat_map(|read| {
                [read.source, read.delta]
                    .into_iter()
                    .flatten()
                    .map(|(p, _)| p)
            }),
        )
    };
    let mut lengths = vec![0; proof.sites.len()];
    let mut head = 0;
    for (n, read) in proof.reads.iter().enumerate() {
        let Some((site, _)) = *read else { continue };
        if n == 0
            || incoming[n] != 1
            || proof.reads[n - 1].is_none()
            || graph.nodes[n - 1].flow != Flow::Next(n)
            || parents(site as usize).any(|p| p as usize > head)
        {
            head = site as usize;
        }
        lengths[head] += 1;
    }
    if lengths.iter().filter(|&&len| len != 0).count() > MAX_CHAIN {
        let mut depth = vec![0; lengths.len()];
        for (head, &len) in lengths.iter().enumerate() {
            let end = head + len as usize;
            let level = 1
                + (head..end)
                    .flat_map(parents)
                    .map(|p| depth[p as usize - 1])
                    .max()
                    .unwrap_or(0);
            if level > MAX_CHAIN {
                return Err(stop("checked batch dependency chain"));
            }
            depth[head..end].fill(level);
        }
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
    pub(super) fn batch(&self, t: &mut Tx, start: u32, count: u32, split: bool) {
        if count == 0 {
            return;
        }
        let mut ready = if self.helpers {
            t.m.c_bool(true)
        } else {
            self.real
        };
        let mut first = t.cu(0);
        let no = t.m.c_bool(false);
        let resource = t.cu(fault::RESOURCE);
        let request = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[self.request, 0]);
        let room = t.testk(op::U_GREATER_THAN_EQUAL, request, 12);
        let data = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[self.data, 0]);
        for site in start..start + count {
            let needed = 5 + 28 * (site + 1 + u32::from(split));
            let fits = t.testk(op::U_GREATER_THAN_EQUAL, data, needed);
            let sized = t.and_b(room, fits);
            let clean = t.testk(op::I_EQUAL, first, 0);
            let skipped = t.sel(clean, resource, first);
            let readable = t.and_b(clean, sized);
            let [read, skip, merge] = [(); 3].map(|_| t.m.id());
            t.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
            t.m.emit_void(op::BRANCH_CONDITIONAL, &[readable, read, skip]);
            t.m.emit_void(op::LABEL, &[read]);
            let (fault, hit, fields) = self.probe(t, site, split);
            let valid = t.testk(op::I_EQUAL, fault, 0);
            let found = t.and_b(valid, hit);
            let all = t.and_b(ready, found);
            let absent = t.not_b(hit);
            let missing = t.and_b(valid, absent);
            let publish = t.and_b(self.real, missing);
            let slot = if self.proof.runs.is_some() {
                1 + 12 * site
            } else {
                0
            };
            let done = t.guarded(publish, |t| self.claim(t, slot, &fields));
            t.m.emit_void(op::BRANCH, &[merge]);
            t.m.emit_void(op::LABEL, &[skip]);
            t.m.emit_void(op::BRANCH, &[merge]);
            t.m.emit_void(op::LABEL, &[merge]);
            first = t.m.emit(op::PHI, t.u32t, &[fault, done, skipped, skip]);
            ready = t.m.emit(op::PHI, t.boolt, &[all, done, no, skip]);
        }
        require(t, ready, |t| t.fault(first));
    }
}
