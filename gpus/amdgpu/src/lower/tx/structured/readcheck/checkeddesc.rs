use super::super::{
    FrozenLoad, SamplerRecipe, SamplerValue, checkedimage, image_forms, pixel_empty_exec_alu,
};
use super::{
    CheckedSite, Graph, Isa, Options, Proof, Res, Route, Tx, View, fault, lower, op, require, stop,
};
use crate::Inst;
use crate::cfg::{WaveSize, scalar_writes};
use std::ops::Range;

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
    /// Private owner tag: bit 16, GFX10 opcode at 7, DIM at 4 and DMASK at 0.
    /// Freeze with this node and its emitted module; never read from a request.
    pub op: u32,
    pub image: CheckedSlice,
    pub sampler: Option<CheckedSlice>,
    /// No direct slice: evaluate the paired recipe at this descriptor ordinal.
    pub sampler_recipe: bool,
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

/// Every reverse path, including a latch, must first intersect the same whole
/// SMEM load. Predecessor edges carry non-load writes, including partial kills.
fn source(
    proof: &Proof,
    incoming: &[Vec<(usize, u128)>],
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
        for &(pred, writes) in &incoming[n] {
            if writes & (((1u128 << width) - 1) << base) != 0 {
                return Err(stop(&format!("checked computed {kind} descriptor clobber")));
            }
            pending.push(pred);
        }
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
    build(words, options, None).map(|(pixel, _)| pixel)
}

impl CheckedPixel {
    /// Like lower_pixel_checked_descriptors, on the exact projected program.
    /// On success replace words with the projected code used by the module.
    /// Returns a callback recipe per sampled binding, None for samplerless uses.
    /// This does not authorize a read or construct a live catalog entry.
    pub fn with_sampler_recipes(
        words: &mut Vec<u32>,
        options: &Options,
    ) -> Res<(Self, Vec<Option<SamplerRecipe>>)> {
        let mut recipes = Vec::new();
        let (pixel, code) = build(words, options, Some(&mut recipes))?;
        if let std::borrow::Cow::Owned(projected) = code {
            *words = projected;
        }
        Ok((pixel, recipes))
    }
}

fn build<'a>(
    words: &'a [u32],
    options: &Options,
    mut recipes: Option<&mut Vec<Option<SamplerRecipe>>>,
) -> Res<(CheckedPixel, std::borrow::Cow<'a, [u32]>)> {
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("checked descriptor control"))?;
    let (graph, words) = checkedimage::earlyend::project(words, graph, options)?;
    let proof = checkedimage::prove(&graph, options, &[], false, true, None)?;
    let wave = if options.wave64 {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let mut incoming = vec![Vec::new(); graph.nodes.len()];
    for (from, node) in graph.nodes.iter().enumerate() {
        if matches!(node.flow, super::super::Flow::Branch { .. })
            && !matches!(node.inst.name(), "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
        {
            return Err(stop("checked descriptor nonuniform branch"));
        }
        for to in node.flow.successors() {
            incoming[to].push((from, checkedimage::edits(&node.inst, wave)));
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
        let sampled = !image_forms::samplerless(i.name());
        let mut sampler = None;
        let mut recipe = None;
        if sampled {
            let direct = source(&proof, &incoming, node, (z >> 21 & 31) * 4, 4);
            if recipes.is_some() {
                let plan = SamplerRecipe::prove(&words, options, node)?;
                if !plan.sites.is_empty() && plan.sites != proof.sites {
                    return Err(stop("checked sampler directory mismatch"));
                }
                let computed = plan
                    .values
                    .iter()
                    .any(|v| matches!(v, SamplerValue::Scalar { .. }));
                if !computed {
                    sampler = Some(direct?);
                } else if direct.is_ok() {
                    return Err(stop("checked sampler definition mismatch"));
                }
                recipe = Some(plan);
            } else {
                sampler = Some(direct?);
            }
        }
        if let Some(rows) = &mut recipes {
            rows.push(recipe);
        }
        let sampler_recipe = sampled && sampler.is_none();
        let slot = descriptors.len() as u32;
        let dim = i.raw[0] >> 3 & 7;
        let mask = i.raw[0] >> 8 & 15;
        descriptors.push(CheckedDescriptor {
            node,
            binding: Tx::image_slot(slot),
            op: 0x10000 | (u32::from(i.op().opcode) << 7) | (dim << 4) | mask,
            image,
            sampler,
            sampler_recipe,
        });
        let key = if sampler_recipe {
            (1 << 31) | node as u32
        } else {
            sampler.map_or(u32::MAX, CheckedSlice::key)
        };
        samples.push([image.key(), key]);
    }
    if descriptors.is_empty() {
        return Err(stop("checked descriptor no uses"));
    }
    let recipe = checkedimage::Recipe {
        retired_tail: matches!(words, std::borrow::Cow::Owned(_)),
        proof,
        loads: &[],
        samples: &samples,
        descriptors: &descriptors,
    };
    let module = lower(&words, options, Route::CheckedImages(&recipe))?;
    let pixel = CheckedPixel {
        module,
        sites: recipe.proof.sites,
        descriptors,
    };
    Ok((pixel, words))
}

impl<'a> View<'a> {
    pub(in super::super) fn with_descriptors(
        mut self,
        descriptors: &'a [CheckedDescriptor],
    ) -> Self {
        self.descriptors = descriptors;
        self
    }

    pub(in super::super) fn authorize(
        &self,
        t: &mut Tx,
        graph: &Graph,
        nodes: &[usize],
    ) -> Res<usize> {
        if self.descriptors.is_empty() {
            return Ok(1);
        }
        let start = self
            .descriptors
            .binary_search_by_key(&nodes[0], |d| d.node)
            .map_err(|_| stop("checked descriptor unknown use"))?;
        let count = group(graph, nodes, &self.descriptors[start..]);
        let valid = t.m.c_bool(true);
        self.descriptions(t, start..start + count, valid, |t, slot| {
            let d = self.descriptors[slot];
            let z = graph.nodes[d.node].inst.raw[1];
            let mut words = [t.cu(0); 12];
            for (j, word) in words[..8].iter_mut().enumerate() {
                *word = t.sreg((z >> 16 & 31) * 4 + j as u32);
            }
            if d.sampler.is_some() || d.sampler_recipe {
                for (j, word) in words[8..].iter_mut().enumerate() {
                    *word = t.sreg((z >> 21 & 31) * 4 + j as u32);
                }
            }
            (d.node, words)
        });
        Ok(count)
    }

    pub(super) fn descriptions<const N: usize>(
        &self,
        t: &mut Tx,
        slots: Range<usize>,
        valid: u32,
        expected: impl Fn(&mut Tx, usize) -> (usize, [u32; N]),
    ) {
        let zero = t.cu(0);
        let one = t.cu(1);
        let resource = t.cu(fault::RESOURCE);
        let no = t.m.c_bool(false);
        let request = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[self.request, 0]);
        let fits = t.testk(op::U_GREATER_THAN_EQUAL, request, 12);
        let room = t.and_b(valid, fits);
        let len = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[self.data, 0]);
        let width = 6 + N as u32;
        let mut first = zero;
        let mut ready = t.m.c_bool(true);
        for slot in slots {
            let record = 5 + 28 * self.proof.sites.len() as u32 + width * slot as u32;
            let fits = t.testk(op::U_GREATER_THAN_EQUAL, len, record + width);
            let sized = t.and_b(room, fits);
            let clean = t.test(op::I_EQUAL, first, zero);
            let readable = t.and_b(clean, sized);
            let [read, skip, merge] = [(); 3].map(|_| t.m.id());
            t.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
            t.m.emit_void(op::BRANCH_CONDITIONAL, &[readable, read, skip]);
            t.m.emit_void(op::LABEL, &[read]);
            let (node, words) = expected(t, slot);
            let id = t.cu(node as u32);
            let [lo, hi, attempt, root] = [0, 1, 2, 3].map(|k| self.load(t, k));
            let header = [one, lo, hi, attempt, id, root];
            let mut absent = t.m.c_bool(true);
            let mut hit = absent;
            for (j, word) in header.into_iter().chain(words).enumerate() {
                let actual = self.load(t, record + j as u32);
                let empty = t.test(op::I_EQUAL, actual, zero);
                absent = t.and_b(absent, empty);
                let same = t.test(op::I_EQUAL, actual, word);
                hit = t.and_b(hit, same);
            }
            let known = t.or_b(absent, hit);
            let fault = t.sel(known, zero, resource);
            let all = t.and_b(ready, hit);
            let done = t.guarded(absent, |t| {
                let mut fields = [zero; 12];
                fields[..6].copy_from_slice(&[one, t.cu(2), lo, hi, attempt, id]);
                self.report(t, 0, &fields);
            });
            t.m.emit_void(op::BRANCH, &[merge]);
            t.m.emit_void(op::LABEL, &[skip]);
            t.m.emit_void(op::BRANCH, &[merge]);
            t.m.emit_void(op::LABEL, &[merge]);
            first = t.m.emit(op::PHI, t.u32t, &[fault, done, resource, skip]);
            ready = t.m.emit(op::PHI, t.boolt, &[all, done, no, skip]);
        }
        require(t, ready, |t| t.fault(first));
    }
}

fn transparent(i: &Inst) -> bool {
    pixel_empty_exec_alu(i) && scalar_writes(i, WaveSize::Wave64) == 0
}

fn group(graph: &Graph, nodes: &[usize], descriptors: &[CheckedDescriptor]) -> usize {
    let head = descriptors[0];
    if head.sampler_recipe {
        return 1;
    }
    let mut count = 1;
    let mut waited = false;
    for &n in &nodes[1..] {
        let i = &graph.nodes[n].inst;
        if i.name() == "S_WAITCNT" {
            waited |= i.raw[0] & 0x3f00 == 0;
        } else if let Some(d) = descriptors.get(count).filter(|d| d.node == n) {
            if d.sampler_recipe {
                break;
            }
            if waited
                && [Some(d.image), d.sampler].into_iter().flatten().any(|s| {
                    s.site != head.image.site && head.sampler.is_none_or(|p| p.site != s.site)
                })
            {
                break;
            }
            count += 1;
        } else if !transparent(i) {
            break;
        }
    }
    count
}
#[test]
fn cmpx_splits_descriptor_group() {
    let sample = [0xf080_0f08, 0x0082_0802];
    let code = [&sample[..], &[0x7c22_0f02], &sample, &[0xbf81_0000]].concat();
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    assert_eq!(graph.nodes[1].inst.name(), "V_CMPX_LT_F32");
    let descriptors = [0, 2].map(|node| CheckedDescriptor {
        node,
        binding: 3 + node as u32 / 2,
        op: 0x1101f,
        image: CheckedSlice { site: 0, first: 0 },
        sampler: Some(CheckedSlice { site: 0, first: 8 }),
        sampler_recipe: false,
    });
    assert_eq!(group(&graph, &[0, 1, 2], &descriptors), 1);
}
