use super::super::{FrozenLoad, checkedimage, image_forms};
use super::{
    CheckedSite, Graph, Isa, Options, Proof, Res, Route, Tx, View, check, fault, lower, op,
    require, stop,
};
use crate::Inst;

/// Index into CheckedPixel::sites and dword offset inside its immutable payload.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CheckedSlice {
    pub site: u32,
    pub first: u32,
}

impl CheckedSlice {
    fn key(self) -> u32 {
        self.site * 16 + self.first
    }
}

/// The node indexes the decoded graph, not the instruction word stream. Its
/// opcode, dimension and controls fix the required typed set 1 binding.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CheckedDescriptor {
    pub node: usize,
    pub binding: u32,
    pub image: CheckedSlice,
    pub sampler: Option<CheckedSlice>,
}

#[derive(Debug)]
pub struct CheckedPixel {
    pub module: Vec<u32>,
    pub sites: Vec<CheckedSite>,
    pub descriptors: Vec<CheckedDescriptor>,
}

/// Symbolic offsets for the image provenance walk only. Nothing goes in the
/// frozen prefix: the checked issue remains at the original instruction.
pub(in super::super) fn spans(proof: &Proof) -> Vec<FrozenLoad> {
    proof
        .reads
        .iter()
        .enumerate()
        .filter_map(|(site, &read)| {
            let (index, dst) = read?;
            Some(FrozenLoad {
                site,
                dst,
                words: proof.sites[index as usize].words,
                offset: index * 16,
                guarded: false,
            })
        })
        .collect()
}

/// Scalar edits have already been excluded by checkedimage. Every reverse
/// path, including a latch, must first intersect the same whole SMEM load.
fn source(
    proof: &Proof,
    incoming: &[Vec<usize>],
    node: usize,
    base: u32,
    width: u32,
) -> Res<CheckedSlice> {
    let kind = if width == 8 { "image" } else { "sampler" };
    let missing = || stop(&format!("checked descriptor missing {kind} producer"));
    let mut found = None;
    let mut pending = vec![node];
    let mut seen = vec![false; incoming.len()];
    while let Some(n) = pending.pop() {
        if std::mem::replace(&mut seen[n], true) {
            continue;
        }
        if let Some((site, dst)) = proof.reads[n] {
            let end = dst + proof.sites[site as usize].words;
            if dst < base + width && base < end {
                if dst > base || end < base + width {
                    return Err(stop(&format!("checked descriptor spliced {kind}")));
                }
                let slice = CheckedSlice {
                    site,
                    first: base - dst,
                };
                if found.replace(slice).is_some_and(|old| old != slice) {
                    return Err(stop(&format!("checked descriptor selected {kind}")));
                }
                continue;
            }
        }
        if n == 0 || incoming[n].is_empty() {
            return Err(missing());
        }
        pending.extend_from_slice(&incoming[n]);
    }
    found.ok_or_else(missing)
}

/// Private attempts only, as for lower_pixel_checked. Append one 18-word
/// record per use after all static byte slots in 136. All zero requests
/// kind 2 at 135, keyed by graph node with six trailing zeros. Otherwise:
/// state (1 ready, 2 invalid), epoch low/high, attempt, node, root version,
/// eight image and four sampler words (zero for absent). Only ready with an
/// exact tuple may sample. Bind legal inert resources for non-ready slots.
/// The host must pin the module, header, typed bindings and backing together,
/// authorize uploads only on real demand or independent proof, and recheck
/// all versions before publication. A fault dominates any pending request.
pub fn lower_pixel_checked_descriptors(words: &[u32], options: &Options) -> Res<CheckedPixel> {
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("checked descriptor control"))?;
    let proof = checkedimage::prove(&graph, options, &[], false, true, None)?;
    let mut incoming = vec![Vec::new(); graph.nodes.len()];
    for (from, node) in graph.nodes.iter().enumerate() {
        if matches!(node.flow, super::super::Flow::Branch { .. })
            && !matches!(node.inst.name(), "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
        {
            return Err(stop("checked descriptor nonuniform branch"));
        }
        for to in node.flow.successors() {
            incoming[to].push(from);
        }
    }
    let mut descriptors = Vec::new();
    let mut samples = Vec::new();
    for (node, instruction) in graph.nodes.iter().enumerate() {
        let i = &instruction.inst;
        if !image_forms::sampled(i.name()) {
            continue;
        }
        if descriptors.len() == crate::lower::MAX_SNAPSHOT_IMAGES {
            return Err(stop("checked descriptor binding limit"));
        }
        let z = i.raw[1];
        let image = source(&proof, &incoming, node, (z >> 16 & 31) * 4, 8)?;
        let sampler = if image_forms::samplerless(i.name()) {
            None
        } else {
            Some(source(&proof, &incoming, node, (z >> 21 & 31) * 4, 4)?)
        };
        let slot = descriptors.len() as u32;
        descriptors.push(CheckedDescriptor {
            node,
            binding: Tx::image_slot(slot),
            image,
            sampler,
        });
        samples.push([image.key(), sampler.map_or(u32::MAX, CheckedSlice::key)]);
    }
    if descriptors.is_empty() {
        return Err(stop("checked descriptor no uses"));
    }
    let recipe = checkedimage::Recipe {
        proof,
        loads: &[],
        samples: &samples,
        descriptors: &descriptors,
    };
    let module = lower(words, options, Route::CheckedImages(&recipe))?;
    Ok(CheckedPixel {
        module,
        sites: recipe.proof.sites,
        descriptors,
    })
}

impl<'a> View<'a> {
    pub(in super::super) fn with_descriptors(
        mut self,
        descriptors: &'a [CheckedDescriptor],
    ) -> Self {
        self.descriptors = descriptors;
        self
    }

    pub(in super::super) fn authorize(&self, t: &mut Tx, node: usize, i: &Inst) -> Res<()> {
        if self.descriptors.is_empty() {
            return Ok(());
        }
        let index = self
            .descriptors
            .binary_search_by_key(&node, |d| d.node)
            .map_err(|_| stop("checked descriptor unknown use"))?;
        let slot = 5 + 28 * self.proof.sites.len() as u32 + 18 * index as u32;
        let len = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[self.data, 0]);
        let fits = t.testk(op::U_GREATER_THAN_EQUAL, len, slot + 18);
        check(t, fits, fault::RESOURCE);
        let zero = t.cu(0);
        let one = t.cu(1);
        let epoch_lo = self.load(t, 0);
        let epoch_hi = self.load(t, 1);
        let attempt = self.load(t, 2);
        let id = t.cu(node as u32);
        let mut expected = [zero; 18];
        expected[..6].copy_from_slice(&[one, epoch_lo, epoch_hi, attempt, id, self.load(t, 3)]);
        let z = i.raw[1];
        for j in 0..8 {
            expected[6 + j] = t.sreg((z >> 16 & 31) * 4 + j as u32);
        }
        if self.descriptors[index].sampler.is_some() {
            for j in 0..4 {
                expected[14 + j] = t.sreg((z >> 21 & 31) * 4 + j as u32);
            }
        }
        let mut absent = t.m.c_bool(true);
        let mut ready = absent;
        for (j, word) in expected.into_iter().enumerate() {
            let actual = self.load(t, slot + j as u32);
            let empty = t.test(op::I_EQUAL, actual, zero);
            absent = t.and_b(absent, empty);
            let same = t.test(op::I_EQUAL, actual, word);
            ready = t.and_b(ready, same);
        }
        let known = t.not_b(absent);
        require(t, known, |t| {
            let mut fields = [zero; 12];
            fields[..6].copy_from_slice(&[one, t.cu(2), epoch_lo, epoch_hi, attempt, id]);
            self.report(t, 0, &fields);
        });
        check(t, ready, fault::RESOURCE);
        Ok(())
    }
}
