use super::readcheck::{self, CheckedSite, Proof};
use super::{
    Flow, FrozenLoad, Graph, Isa, Options, Res, Route, WaveSize, image_forms, lower, stop,
};
use super::{Plan, coverage, exports, image_regions::Bindings, images};
use crate::cfg::scalar_writes;

pub(super) const USER: u32 = 1 << 30;

pub(super) struct Recipe<'a> {
    pub(super) proof: Proof,
    pub(super) loads: &'a [FrozenLoad],
    pub(super) samples: &'a [[u32; 2]],
}

impl Recipe<'_> {
    pub(super) fn bind<'g>(
        &self,
        graph: &'g Graph,
        plan: &Plan,
        options: &Options,
        wave: WaveSize,
    ) -> Res<(coverage::Coverage<'g>, Bindings)> {
        let proof = coverage::Coverage::prove(graph, wave)
            .or_else(|_| coverage::Coverage::cohorts(graph, wave))?;
        if proof.discards()
            || proof.retirement.is_some()
            || proof.control.masked.contains(&true)
            || proof.data.iter().any(Option::is_some)
        {
            return Err(stop("checked image requires uniform scalar participation"));
        }
        exports::prove(graph, options.color_format)?;
        let bindings = images::prove(
            graph,
            plan,
            self.loads,
            self.samples,
            &proof,
            options.ps_input_addr,
            images::Sources::Checked {
                users: options.user_sgprs,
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
    let proof = prove(&graph, options, loads)?;
    let recipe = Recipe {
        proof,
        loads,
        samples,
    };
    let module = lower(words, options, Route::CheckedImages(&recipe))?;
    Ok((module, recipe.proof.sites))
}

fn prove(graph: &Graph, options: &Options, loads: &[FrozenLoad]) -> Res<Proof> {
    let wave = if options.wave64 {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let mut proof = Proof {
        sites: Vec::new(),
        reads: vec![None; graph.nodes.len()],
        cutoff: None,
    };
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
        if name == "EXP" && i.field("TGT") == Some(9) {
            return Err(stop("checked image null export"));
        }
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
            if name.contains("LANE") || super::dpp::present(i) || name.starts_with("V_CMPX") {
                return Err(stop("checked image peer or coverage effect"));
            }
            if !matches!(name, "S_WQM_B32" | "S_WQM_B64") || i.field("SDST") != Some(126) {
                written |= super::scalar::decode(i)
                    .map_or_else(|| scalar_writes(i, wave), |alu| alu.writes);
            }
            continue;
        }
        let (dst, read) = readcheck::pointer(i)?;
        if read.root + 2 > options.user_sgprs {
            return Err(stop("checked image dependent root"));
        }
        roots |= 3 << read.root;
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
        if proof.sites.first().is_some_and(|s| s.root != read.root) {
            return Err(stop("checked image multiple roots"));
        }
        if proof.sites.len() == 33 {
            return Err(stop("checked site limit"));
        }
        checked |= span;
        proof.reads[site] = Some((proof.sites.len() as u32, dst));
        proof.sites.push(read);
    }
    if frozen.len() != 0 || proof.sites.is_empty() {
        return Err(stop("checked image missing read"));
    }
    if descriptors & checked != 0 {
        return Err(stop("image or sampler descriptor from checked read"));
    }
    if descriptors & written != 0 {
        return Err(stop("checked image descriptor clobber"));
    }
    if roots & (written | checked | prefetched) != 0 {
        return Err(stop("checked image overwritten root"));
    }
    Ok(proof)
}
