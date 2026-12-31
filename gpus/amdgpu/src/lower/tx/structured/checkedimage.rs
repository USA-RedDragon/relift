use super::readcheck::roots::math::Plan as MathPlan;
use super::readcheck::{self, CheckedRead, CheckedSite, Proof};
use super::{
    Flow, FrozenLoad, Graph, Isa, Options, Res, Route, WaveSize, image_forms, lower, stop,
};
use super::{Plan, coverage, exports, image_regions::Bindings, images};
use crate::cfg::scalar_writes;

pub(super) mod earlyend;
pub(super) mod quad;

pub(super) const USER: u32 = 1 << 30;

pub(super) struct Recipe<'a> {
    pub(super) retired_tail: bool,
    pub(super) proof: Proof,
    pub(super) loads: &'a [FrozenLoad],
    pub(super) samples: &'a [[u32; 2]],
    pub(super) descriptors: &'a [super::CheckedDescriptor],
}

impl Proof {
    /// Checked image construction has proved immutable root and offset
    /// expressions on every incoming edge. Each reached run can miss once
    /// per epoch. Charge demand bindings separately, even when grouped.
    pub(super) fn issued_groups(&self, graph: &Graph, descriptors: usize) -> Option<usize> {
        if graph
            .nodes
            .iter()
            .enumerate()
            .any(|(n, node)| node.inst.encoding().name == "ENC_SMEM" && self.reads[n].is_none())
        {
            return None;
        }
        let groups = self.runs.as_ref().map_or(self.sites.len(), |runs| {
            runs.iter().filter(|&&len| len != 0).count()
        });
        Some(groups + descriptors)
    }
}

impl Recipe<'_> {
    pub(super) fn bind<'g>(
        &self,
        graph: &'g Graph,
        plan: &Plan,
        options: &Options,
        wave: WaveSize,
    ) -> Res<(coverage::Coverage<'g>, Bindings)> {
        let demand = !self.descriptors.is_empty();
        let proof = if let Some(exit) = null_exit(graph)? {
            readcheck::export::prove(graph, options.color_format)?;
            let retired_scalar = self.retired_tail
                && matches!(
                    graph.nodes[exit].inst.name(),
                    "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1"
                );
            let mode = coverage::CheckedMode {
                exit: Some(exit),
                retired_scalar,
                demand,
                issued: None,
            };
            coverage::Coverage::checked(graph, wave, mode)?
        } else {
            let issued = self.proof.issued_groups(graph, self.descriptors.len());
            let mode = coverage::CheckedMode {
                demand,
                issued,
                ..Default::default()
            };
            let proof = coverage::Coverage::checked(graph, wave, mode)
                .or_else(|_| coverage::Coverage::checked_cohorts(graph, wave, issued))?;
            exports::prove(graph, options.color_format, false)?;
            proof
        };
        if proof.discards()
            || proof.retirement.is_some()
            || proof.control.masked.contains(&true)
            || proof.data.iter().any(Option::is_some)
        {
            return Err(stop("checked image requires uniform scalar participation"));
        }
        let spans;
        let loads = if self.descriptors.is_empty() {
            self.loads
        } else {
            spans = readcheck::checkeddesc::spans(&self.proof);
            &spans
        };
        let bindings = images::prove(
            graph,
            plan,
            loads,
            self.samples,
            &proof,
            options.ps_input_addr,
            images::Sources::Checked {
                users: options.user_sgprs,
                demand,
            },
        )?;
        Ok((proof, bindings))
    }

    pub(super) fn slots(&self, count: usize) -> Option<Vec<Option<u32>>> {
        (!self.loads.is_empty()).then(|| {
            let mut slots = vec![None; count];
            for load in self.loads {
                slots[load.site] = Some(load.offset);
            }
            slots
        })
    }
}

/// Private attempts only, with the same checked bindings as lower_pixel_checked.
/// The caller authorizes the unconditional frozen prefix before submission and
/// binds its words at 7. In ordinary image binding order, each source is a
/// frozen word offset or (1 << 30) | USER_SGPR index. MAX means no sampler.
/// Validate each view and sampler against the instruction, pin all backing
/// and reset all private draw state on retry. No early tests or visible effects.
/// Helpers share the immutable scalar path, including misses, but never report.
pub fn lower_pixel_checked_images(
    words: &[u32],
    options: &Options,
    loads: &[FrozenLoad],
    samples: &[[u32; 2]],
) -> Res<(Vec<u32>, Vec<CheckedSite>)> {
    let (module, proof) = build(words, options, loads, samples, false, None)?;
    Ok((module, proof.sites))
}

impl CheckedSite {
    /// Like lower_math, with the image proof and no unvalidated frozen prefix.
    pub fn lower_image_math(
        words: &[u32],
        options: &Options,
        samples: &[[u32; 2]],
    ) -> Res<(Vec<u32>, Vec<u32>)> {
        let mut plan = MathPlan::default();
        let (module, _) = build(words, options, &[], samples, true, Some(&mut plan))?;
        let table = plan.finish(words, options, &module)?;
        Ok((module, table))
    }

    /// As lower_pixel_checked_images, with lower_roots v2 reports and recipes.
    /// A frozen prefix is not a resident answer and cannot supply a pointer.
    pub fn lower_image_roots(
        words: &[u32],
        options: &Options,
        loads: &[FrozenLoad],
        samples: &[[u32; 2]],
    ) -> Res<(Vec<u32>, Vec<CheckedRead>)> {
        let (module, proof) = build(words, options, loads, samples, true, None)?;
        Ok((module, proof.recipes))
    }
}

fn build(
    words: &[u32],
    options: &Options,
    loads: &[FrozenLoad],
    samples: &[[u32; 2]],
    rich: bool,
    math: Option<&mut MathPlan>,
) -> Res<(Vec<u32>, Proof)> {
    if samples.is_empty() || samples.len() > crate::lower::MAX_SNAPSHOT_IMAGES {
        return Err(stop("checked image binding count"));
    }
    if samples
        .iter()
        .any(|&[image, sampler]| image >= 1 << 31 || sampler != u32::MAX && sampler >= 1 << 31)
    {
        return Err(stop("checked computed descriptor"));
    }
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("checked image control"))?;
    let (graph, words) = earlyend::project(words, graph, options)?;
    let proof = prove(&graph, options, loads, rich, false, math)?;
    let recipe = Recipe {
        retired_tail: matches!(words, std::borrow::Cow::Owned(_)),
        proof,
        loads,
        samples,
        descriptors: &[],
    };
    let module = lower(&words, options, Route::CheckedImages(&recipe))?;
    Ok((module, recipe.proof))
}

/// A single forward edge to a sole null after the color path. No other edge
/// can bypass the comparison or exact restore. A VCC vote must refer to the
/// immediately preceding WQM comparison, not an older mask or an inactive arm.
fn null_exit(graph: &Graph) -> Res<Option<usize>> {
    let nodes = &graph.nodes;
    let Some(null) = nodes
        .iter()
        .position(|n| n.inst.name() == "EXP" && n.inst.field("TGT") == Some(9))
    else {
        return Ok(None);
    };
    let reject = || stop("checked image null export needs uniform terminal branch");
    let mut branches = nodes
        .iter()
        .enumerate()
        .filter(|(_, n)| matches!(n.flow, Flow::Branch { .. } | Flow::Jump(_)));
    let (k, branch) = branches.next().ok_or_else(reject)?;
    if branches.next().is_some()
        || null + 2 != nodes.len()
        || k < 2
        || k + 1 >= null
        || !matches!(branch.flow, Flow::Branch { taken, fallthrough }
            if taken == null && fallthrough == k + 1)
    {
        return Err(reject());
    }
    match branch.inst.name() {
        "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => (),
        "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" if nodes[k - 2].inst.name().starts_with("V_CMP_") => {}
        _ => return Err(reject()),
    }
    Ok(Some(k))
}

pub(super) fn edits(i: &crate::Inst, wave: WaveSize) -> u128 {
    if image_forms::sampled(i.name())
        || i.encoding().name == "ENC_SMEM"
        || super::dpp::present(i)
        || matches!(i.name(), "S_WQM_B32" | "S_WQM_B64") && i.field("SDST") == Some(126)
    {
        return 0;
    }
    super::scalar::decode(i).map_or_else(|| scalar_writes(i, wave), |alu| alu.writes)
}

pub(super) fn prove(
    graph: &Graph,
    options: &Options,
    loads: &[FrozenLoad],
    rich: bool,
    demand: bool,
    math: Option<&mut MathPlan>,
) -> Res<Proof> {
    let wave = if options.wave64 {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let mut proof = Proof {
        math: false,
        recipes: Vec::new(),
        sites: Vec::new(),
        reads: vec![None; graph.nodes.len()],
        cutoff: None,
        runs: None,
        buffers: Vec::new(),
        on_demand: false,
    };
    if graph.nodes.iter().any(|node| {
        readcheck::spill::addtid(&node.inst) || readcheck::spill::width(&node.inst).is_some()
    }) {
        return Err(stop("checked image private memory"));
    }
    let mut frozen = loads.iter();
    let mut offset = 0;
    let mut prefix = true;
    let mut roots = 0u128;
    let mut prefetched = 0u128;
    let mut checked = 0u128;
    let mut written = 0u128;
    let mut descriptors = 0u128;
    for (site, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        let name = i.name();
        prefix &= matches!(node.flow, Flow::Next(_));
        if image_forms::sampled(name) {
            prefix = false;
            let z = i.raw[1];
            descriptors |= 255 << ((z >> 16 & 31) * 4);
            if !image_forms::samplerless(name) {
                descriptors |= 15 << ((z >> 21 & 31) * 4);
            }
            continue;
        }
        if i.encoding().name != "ENC_SMEM" {
            if super::dpp::present(i) {
                quad::validate(i, options)?;
                continue;
            }
            if name.contains("LANE") || name.starts_with("V_CMPX") {
                return Err(stop("checked image peer or coverage effect"));
            }
            written |= edits(i, wave);
            continue;
        }
        let (dst, read) = if rich && frozen.len() == 0 {
            readcheck::roots::decode(i)?
        } else {
            let pair = readcheck::pointer(i)?;
            if pair.1.root + 2 > options.user_sgprs {
                return Err(stop("checked image dependent root"));
            }
            roots |= 3 << pair.1.root;
            pair
        };
        let span = ((1u128 << read.words) - 1) << dst;
        if let Some(load) = frozen.next() {
            let expected = FrozenLoad {
                site,
                dst,
                words: read.words,
                offset,
                guarded: false,
            };
            offset += read.words;
            if !prefix || *load != expected || offset > crate::lower::MAX_SNAPSHOT_WORDS {
                return Err(stop("checked image frozen prefix"));
            }
            prefetched |= span;
            continue;
        }
        if !rich && proof.sites.first().is_some_and(|s| s.root != read.root) {
            return Err(stop("checked image multiple roots"));
        }
        let limit = if rich {
            CheckedSite::BATCH_LIMIT
        } else {
            CheckedSite::LIMIT
        };
        if proof.sites.len() == limit {
            return Err(stop("checked site limit"));
        }
        checked |= span;
        proof.reads[site] = Some((proof.sites.len() as u32, dst));
        proof.sites.push(read);
    }
    if frozen.len() != 0 || proof.sites.is_empty() {
        return Err(stop("checked image missing read"));
    }
    if !demand && descriptors & checked != 0 {
        return Err(stop("image or sampler descriptor from checked read"));
    }
    if !demand && descriptors & written != 0 {
        return Err(stop("checked image descriptor clobber"));
    }
    if roots & (written | checked | prefetched) != 0 {
        return Err(stop("checked image overwritten root"));
    }
    if rich {
        readcheck::roots::prove(graph, options, &mut proof, math)?;
        readcheck::coverage::check_masks(graph, options.wave64)?;
    }
    Ok(proof)
}
