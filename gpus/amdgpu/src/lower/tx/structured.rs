use super::{LowerError, Options, Res, Stage, Tx, op};
use crate::Isa;
use crate::cfg::{Flow, Graph, WaveSize, first_key, progress};
use crate::regions::{self, Body, Edge, Plan, Step, Tail};

use crate::lower::SampledInputs;

mod checkedimage;
pub use checkedimage::lower_pixel_checked_images;
mod coverage;
mod dpp;
mod exports;
mod facts;
mod frozen;
mod half;
pub(super) mod image_forms;
pub use image_forms::{compute_image, fast};
mod image_regions;
mod images;
mod loop_regions;
mod predicates;
mod readcheck;
pub use readcheck::checkeddesc::{
    CheckedDescriptor, CheckedPixel, CheckedSlice, lower_pixel_checked_descriptors,
};
pub use readcheck::{
    CheckedBuffer, CheckedRead, CheckedSite, lower_pixel_checked, lower_pixel_checked_buffers,
};
mod sampler_math;
pub use sampler_math::{SamplerRecipe, SamplerValue};
mod scalar;
mod words;
pub use images::pixel_empty_exec_alu;
mod lanes;
mod launch;
mod live;
pub use live::{PixelAot, PixelImageUse, PixelLimits, PixelSite, lower_pixel_aot};
mod mask_data;
pub use lanes::project_pixel_lanes;
pub use mask_data::{PixelMaskStep, pixel_mask_flow};
mod waits;
pub use waits::normalize_pixel_wait;
mod width;
use width::MaskWidth;
#[cfg(test)]
mod predicate_tests;
pub use frozen::FrozenLoad;

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(format!("pixel loop {reason}"))
}

fn project_keys(graph: &Graph, words: &[u32], wave: WaveSize) -> Res<Option<Graph>> {
    if !graph
        .nodes
        .iter()
        .any(|n| n.inst.name() == "V_READFIRSTLANE_B32")
    {
        return Ok(None);
    }
    let mut projected = words.to_vec();
    let splits = first_key::prove(graph, wave);
    if splits.is_empty() {
        return Err(stop("first lane partition unproved"));
    }
    for split in splits.into_values() {
        let split = split.map_err(|reason| match reason {
            first_key::Stop::DescriptorSource | first_key::Stop::NonUniformDescriptor(_) => {
                stop("first lane descriptor binding unproved")
            }
            _ => stop("first lane partition unproved"),
        })?;
        let key = u32::from(split.key_vgpr);
        let start = graph.nodes[split.header].word;
        let end = graph.nodes[split.latch].word;
        projected[start..=end].fill(0xbf80_0000);
        projected[start] = 0x7e00_0300 | key << 17 | key;
        for n in split.body {
            let node = &graph.nodes[n];
            let i = &node.inst;
            if matches!(i.name(), "S_NOP" | "S_WAITCNT" | "S_MOV_B32") {
                continue;
            }
            if !matches!(i.encoding().name, "ENC_VOP1" | "ENC_VOP2") {
                return Err(stop("first lane scalar body unproved"));
            }
            projected[node.word] = if i.name() == "V_MOVRELS_B32" {
                let src = split
                    .constant_key
                    .and_then(|k| (i.raw[0] as u8).checked_add(k))
                    .ok_or_else(|| stop("first lane relative index unproved"))?;
                (i.raw[0] & !0x1ffff) | 0x300 | u32::from(src)
            } else if matches!(i.field("SRC0"), Some(0..=105)) {
                (i.raw[0] & !511) | 256 | key
            } else {
                i.raw[0]
            };
        }
    }
    Graph::decode(Isa::Ps5, &projected)
        .map(Some)
        .map_err(|_| stop("first lane control"))
}

pub fn lower_pixel_loop(words: &[u32], options: &Options) -> Res<Vec<u32>> {
    lower(words, options, Route::Loop)
}

/// An acyclic center arithmetic fallback after the ordinary route refused.
pub fn lower_pixel_sdwa(words: &[u32], options: &Options) -> Res<Vec<u32>> {
    lower(words, options, Route::Sdwa)
}

/// The caller proves the ordered read recipes, including their SCC guards,
/// against this same program and binds the resulting immutable draw snapshot.
pub fn lower_pixel_frozen(words: &[u32], options: &Options, loads: &[FrozenLoad]) -> Res<Vec<u32>> {
    lower(words, options, Route::Frozen(loads))
}

/// The caller proves the ordered scalar recipes and the draw path of every
/// arm-local binding. In sample order, allocate a slot unless a guarded
/// sample reuses an earlier unconditional pair of frozen word offsets.
pub fn lower_pixel_images(
    words: &[u32],
    options: &Options,
    loads: &[FrozenLoad],
    samples: &[[u32; 2]],
) -> Res<Vec<u32>> {
    lower_pixel_images_with_discard(words, options, loads, samples).map(|(module, _)| module)
}

/// Returns the same module and the late-discard requirement proved for its exports.
pub fn lower_pixel_images_with_discard(
    words: &[u32],
    options: &Options,
    loads: &[FrozenLoad],
    samples: &[[u32; 2]],
) -> Res<(Vec<u32>, bool)> {
    if SampledInputs::center_xy(options.ps_input_addr)
        && options.ps_input_addr & 0x400 != 0
        && options.ps_live_inputs.is_none()
    {
        let mut xy = options.clone();
        xy.ps_input_addr = 0x302;
        if let Ok(spv) = lower_with_slots(words, &xy, Route::Images(loads, samples), None) {
            return Ok(spv);
        }
    }
    lower_with_slots(words, options, Route::Images(loads, samples), None)
}

/// Returns the unconditional sample indices to keep, in binding order.
/// The final flags report discard and the draw-time UNORM requirement
/// for a depth value derived from a texel. Legacy layouts and bytes are unchanged.
/// For marked images or samplers the caller proves all eight or four draw-uniform words
/// and supplies bit 31 plus the sample instruction index instead of an offset.
/// Unlike a frozen span this key never aliases another instruction or a fetch.
pub fn lower_pixel_material(
    words: &[u32],
    options: &Options,
    loads: &[FrozenLoad],
    samples: &[[u32; 2]],
) -> Res<(Vec<u32>, Vec<usize>, bool, bool)> {
    if SampledInputs::center_xy(options.ps_input_addr)
        && options.ps_input_addr & 0x400 != 0
        && options.ps_live_inputs.is_none()
    {
        let mut xy = options.clone();
        xy.ps_input_addr = 0x302;
        if let Ok(spv) = lower_pixel_material(words, &xy, loads, samples) {
            return Ok(spv);
        }
    }
    let mut slots = Vec::new();
    let mut unit_samples = false;
    let (spv, discard) = lower_with_slots(
        words,
        options,
        Route::Images(loads, samples),
        Some((&mut slots, &mut unit_samples)),
    )?;
    Ok((spv, slots, discard, unit_samples))
}

enum Route<'a> {
    Checked(&'a readcheck::Proof),
    CheckedImages(&'a checkedimage::Recipe<'a>),
    Images(&'a [FrozenLoad], &'a [[u32; 2]]),
    Loop,
    Frozen(&'a [FrozenLoad]),
    Sdwa,
}

fn lower(words: &[u32], options: &Options, route: Route<'_>) -> Res<Vec<u32>> {
    lower_with_slots(words, options, route, None).map(|(module, _)| module)
}

fn lower_with_slots(
    words: &[u32],
    options: &Options,
    route: Route<'_>,
    selected: Option<(&mut Vec<usize>, &mut bool)>,
) -> Res<(Vec<u32>, bool)> {
    if options.stage != Stage::Pixel || options.known_answer || options.workgroup.is_some() {
        return Err(stop("requires a pixel graphics launch"));
    }
    if options.user_sgprs > 32 {
        return Err(stop(&format!("USER_SGPR={}", options.user_sgprs)));
    }
    if !matches!(options.color_format, 4 | 9 | 0x14 | 0x44)
        && !options.combined_sampler
        && !matches!(route, Route::Checked(_))
    {
        return Err(stop(&format!(
            "SPI_SHADER_COL_FORMAT={:#x}",
            options.color_format
        )));
    }
    if options.float_mode != 0xc0 {
        return Err(stop(&format!("FLOAT_MODE={:#x}", options.float_mode)));
    }
    if options.ieee || options.native_f32_flush {
        return Err(stop("requires IEEE off and emulated FP32 flush"));
    }
    let sampled = matches!(route, Route::Images(..) | Route::CheckedImages(_));
    let unlinked = sampled && options.ps_live_inputs == Some(options.ps_input_addr & 0x4700);
    if sampled
        && (!options.combined_sampler
            || !SampledInputs::valid(options.ps_input_addr)
            || options.ps_live_inputs.is_some() && !unlinked
            || options.flat_param0)
    {
        return Err(stop(
            "image requires combined sampler and full center launch",
        ));
    }
    if !sampled && (options.combined_sampler || options.flat_param0) {
        return Err(stop("requires unsampled non-flat inputs"));
    }
    if !sampled && !matches!(options.ps_input_addr, 0 | 2 | 0x100 | 0x302) {
        return Err(stop(&format!(
            "SPI_PS_INPUT_ADDR={:#x}",
            options.ps_input_addr
        )));
    }
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("unresolved control"))?;
    let wave = if options.wave64 {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let projected = match route {
        Route::Loop => project_keys(&graph, words, wave)?,
        Route::Checked(_)
        | Route::CheckedImages(_)
        | Route::Frozen(_)
        | Route::Sdwa
        | Route::Images(..) => None,
    };
    let collapsed = projected.is_some();
    let mut graph = projected.unwrap_or(graph);
    if sampled {
        for node in &mut graph.nodes {
            normalize_pixel_wait(&mut node.inst).map_err(stop)?;
            if node.inst.name().starts_with("V_INTERP_") {
                node.inst = SampledInputs::parameter(&node.inst).map_err(stop)?;
            }
        }
        launch::project(&mut graph, options.ps_input_addr)?;
    }
    let plan = regions::build(&graph).map_err(|e| stop(&format!("structure {e:?}")))?;
    let mut coverage = None;
    let mut bindings = image_regions::Bindings::default();
    if !sampled {
        facts::screen(&graph, matches!(route, Route::Checked(_)))?;
    }
    let slots = match route {
        Route::Loop if plan.loops.is_empty() && !collapsed => {
            return Err(stop("missing natural loop"));
        }
        Route::Sdwa => {
            if !plan.loops.is_empty()
                || options.ps_input_addr != 2
                || options.color_format != 4
                || !graph
                    .nodes
                    .iter()
                    .any(|node| node.inst.encoding().name.contains("SDWA"))
            {
                return Err(stop("requires acyclic center SDWA arithmetic"));
            }
            None
        }
        Route::Loop | Route::Checked(_) => None,
        Route::CheckedImages(recipe) => {
            let (proof, binds) = recipe.bind(&graph, &plan, options, wave)?;
            coverage = Some(proof);
            bindings = binds;
            recipe.slots(graph.nodes.len())
        }
        Route::Frozen(loads) => Some(frozen::bind(&graph, loads, None)?),
        Route::Images(loads, samples) => {
            if loads.is_empty() && (options.user_sgprs != 0 || !samples.is_empty()) {
                return Err(stop("frozen scalar recipe count"));
            }
            let prove = |cohorts, reload| {
                let mut proof = if cohorts {
                    coverage::Coverage::cohorts(&graph, wave)?
                } else if selected.is_some() && !samples.is_empty() && options.color_format == 0x14
                {
                    coverage::Coverage::sampled_mrt(&graph, wave)?
                } else {
                    coverage::Coverage::prove(&graph, wave)?
                };
                proof.local_mask_or();
                exports::prove(
                    &graph,
                    options.color_format,
                    selected.is_some() && !samples.is_empty(),
                )?;
                let slots = frozen::bind(&graph, loads, Some(&proof.control.guarded))?;
                let binds = images::prove(
                    &graph,
                    &plan,
                    loads,
                    samples,
                    &proof,
                    options.ps_input_addr,
                    images::Sources::Frozen { reload },
                )?;
                Ok::<_, LowerError>((proof, slots, binds))
            };
            let both = |reload| {
                prove(false, reload).or_else(|old| {
                    prove(true, reload).map_err(|e| stop(&format!("{old}; cohorts: {e}")))
                })
            };
            let (proof, slots, binds) = both(false).or_else(|old| {
                if !plan.loops.is_empty()
                    || !samples.iter().all(|&[image, sampler]| {
                        image < 1 << 31 && (sampler == u32::MAX || sampler < 1 << 31)
                    })
                    || !images::replaces_scalar(&graph)
                {
                    return Err(old);
                }
                both(true).map_err(|new| stop(&format!("{old}; reload: {new}")))
            })?;
            bindings = binds;
            coverage = Some(proof);
            (!loads.is_empty()).then_some(slots)
        }
    };
    let bounds = progress::prove(&graph, wave).map_err(|_| stop("progress unproved"))?;
    let mut visits = vec![1u64; graph.nodes.len()];
    for (header, region) in &plan.loops {
        let bound = *bounds
            .get(header)
            .ok_or_else(|| stop("progress missing header"))?;
        let count = if sampled {
            loop_regions::maximum(bound)
        } else {
            bound.iterations(|_, _| None)
        }
        .ok_or_else(|| stop("loaded budget unproved"))?;
        if count == 0 {
            return Err(stop("empty budget"));
        }
        for &node in &region.members {
            visits[node] = visits[node].saturating_mul(count);
        }
    }
    if visits.into_iter().fold(0u64, u64::saturating_add) > 65536 {
        return Err(stop("budget exceeded"));
    }
    let unit_samples = if let Route::Checked(proof) = route {
        facts::checked(&graph, &plan, options, proof.math)?
    } else if let Route::CheckedImages(recipe) = route {
        facts::checked_images(&graph, &plan, options, coverage.as_ref(), recipe.proof.math)?
    } else {
        facts::prove(
            &graph,
            &plan,
            options,
            slots.is_some(),
            matches!(route, Route::Sdwa),
            coverage.as_ref(),
        )?
    };
    if unit_samples && selected.is_none() {
        return Err(stop("sampled MRTZ needs a draw-time UNORM guard"));
    }
    let mut t = match route {
        Route::Checked(proof) if !proof.buffers.is_empty() => Tx::with_window(options, 134),
        _ => Tx::new(options),
    };
    t.projected_masks = true;
    t.combined_sampler = sampled;
    t.planes = sampled;
    if let Route::Frozen(loads) | Route::Images(loads, _) = route
        && let Some(last) = loads.last()
    {
        let words = last.offset + last.words;
        if let Route::Images(_, samples) = route {
            if let Some((slots, unit)) = selected {
                *unit = unit_samples;
                if samples.len() > 32 || words > crate::lower::MAX_SNAPSHOT_WORDS {
                    bindings.compact(&graph, samples, slots)?;
                } else {
                    slots.extend(0..samples.len());
                }
            }
            if bindings.len() > crate::lower::MAX_SNAPSHOT_IMAGES {
                return Err(stop("structured snapshot image limit"));
            }
        }
        if words > t.shadow_words || bindings.len() > 4 {
            t.shadow_words = words;
        }
    }
    if let Route::CheckedImages(recipe) = route
        && let Some(last) = recipe.loads.last()
    {
        t.shadow_words = t.shadow_words.max(last.offset + last.words);
    }
    t.snapshot_rcp = sampled;
    t.pixel_sqrt = sampled && graph.nodes.iter().any(|n| n.inst.name() == "V_SQRT_F32");
    t.gfx_trig = sampled
        && graph
            .nodes
            .iter()
            .any(|n| matches!(n.inst.name(), "V_SIN_F32" | "V_COS_F32"));
    t.pixel_rsq = sampled && graph.nodes.iter().any(|n| n.inst.name() == "V_RSQ_F32");
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    if matches!(route, Route::Checked(_) | Route::CheckedImages(_)) {
        let helper = t.helper_invocation();
        let inactive = t.m.emit(op::LOAD, t.boolt, &[helper]);
        t.checked_real = Some(t.not_b(inactive));
    }
    if sampled {
        let limit = if unlinked { 0 } else { 31 };
        t.flat_params = SampledInputs::prove(
            graph.nodes.iter().map(|n| &n.inst),
            limit,
            options.ps_input_addr,
        )
        .map_err(stop)?
        .flat;
    }
    t.point = !sampled && options.ps_input_addr == 0x302;
    if sampled {
        launch::emit(&mut t, options, unlinked)?;
    } else {
        t.graphics_inputs(options)?;
    }
    t.point = false;
    let quad_lane = if sampled && graph.nodes.iter().any(|node| dpp::present(&node.inst)) {
        t.quad = true;
        Some(t.check_quad_layout(true, false))
    } else {
        None
    };
    if quad_lane.is_none()
        && coverage
            .as_ref()
            .is_some_and(|c| c.data.iter().flatten().any(|step| step.quad()))
    {
        if options.ps_input_addr != 2 {
            return Err(stop("quad mask requires center inputs"));
        }
        t.quad = true;
        t.check_quad_layout(false, false);
    }
    let mut enabled = vec![0; graph.nodes.len()];
    for step in plan
        .root
        .iter()
        .chain(plan.loops.values().flat_map(|l| &l.body))
    {
        if let Some(node) = step.guard {
            enabled[node] = t.var(0);
        }
    }
    let checked = match route {
        Route::Checked(proof) => Some(proof.bind(&mut t, false)),
        Route::CheckedImages(recipe) => Some(
            recipe
                .proof
                .bind(&mut t, true)
                .with_descriptors(recipe.descriptors),
        ),
        _ => None,
    };
    let schedule = Schedule {
        live: None,
        peer_free: matches!(route, Route::Checked(_)),
        checked,
        graph: &graph,
        plan: &plan,
        enabled,
        exit: t.var(0),
        snapshot: slots.map(|slots| (t.pixel_snapshot_data(), slots)),
        samplers: bindings.bind(&mut t, &graph)?,
        coverage,
        quad_lane,
    };
    schedule.scope(&mut t, &plan.root, None)?;
    t.m.emit_void(op::FUNCTION_END, &[]);
    let discards = schedule.coverage.as_ref().is_some_and(|c| c.discards());
    Ok((t.finish(main, splice, false), discards))
}

struct Schedule<'a> {
    live: Option<live::Invocation<'a>>,
    peer_free: bool,
    checked: Option<readcheck::View<'a>>,
    graph: &'a Graph,
    plan: &'a Plan,
    enabled: Vec<u32>,
    exit: u32,
    snapshot: Option<(u32, Vec<Option<u32>>)>,
    samplers: Vec<Option<u32>>,
    coverage: Option<coverage::Coverage<'a>>,
    quad_lane: Option<u32>,
}

#[derive(Clone, Copy)]
struct Targets {
    again: u32,
    done: u32,
}

impl Schedule<'_> {
    fn scope(&self, t: &mut Tx, steps: &[Step], targets: Option<Targets>) -> Res<()> {
        let zero = t.cu(0);
        for node in steps.iter().filter_map(|s| s.guard) {
            t.st(self.enabled[node], zero);
        }
        for step in steps {
            let join = t.m.id();
            if let Some(node) = step.guard {
                let bit = t.ld(self.enabled[node]);
                let active = t.nz(bit);
                let run = t.m.id();
                t.m.emit_void(op::SELECTION_MERGE, &[join, 0]);
                t.m.emit_void(op::BRANCH_CONDITIONAL, &[active, run, join]);
                t.m.emit_void(op::LABEL, &[run]);
            }
            match &step.body {
                Body::Nodes(nodes) if let Some(live) = &self.live => {
                    live.block(t, self.graph, nodes)?;
                }
                Body::Nodes(nodes) => {
                    let mut authorized = 0;
                    for (index, &n) in nodes.iter().enumerate() {
                        let node = &self.graph.nodes[n];
                        if matches!(node.flow, Flow::Next(_)) {
                            if self.checked.is_some()
                                && node.inst.name() == "EXP"
                                && node.inst.field("TGT") == Some(9)
                            {
                                readcheck::export::retire(t);
                                continue;
                            }
                            if let Some(proof) = &self.coverage {
                                match node.inst.name() {
                                    _ if dpp::present(&node.inst) => {
                                        let lane = self
                                            .quad_lane
                                            .ok_or_else(|| stop("DPP missing layout"))?;
                                        dpp::emit(t, &node.inst, proof.width, lane)?;
                                        continue;
                                    }
                                    _ if proof.restores_projection(n) => {
                                        let one = t.cu(1);
                                        t.set_sreg(126, one);
                                        continue;
                                    }
                                    _ if proof.emit_mask(t, n) || proof.projected(n) => continue,
                                    _ if let Some(step) = proof.data[n] => {
                                        step.emit(t);
                                        continue;
                                    }
                                    _ if proof.restricts(n) => {
                                        let active = t.sreg(106);
                                        t.set_sreg(126, active);
                                        continue;
                                    }
                                    "S_MOV_B32" if node.inst.field("SDST") == Some(124) => continue,
                                    name if image_forms::sampled(name) => {
                                        if let Some(view) = &self.checked {
                                            if authorized == 0 {
                                                authorized =
                                                    view.authorize(t, self.graph, &nodes[index..])?;
                                            }
                                            authorized -= 1;
                                        }
                                        t.sampler_var = self.samplers.get(n).copied().flatten();
                                        let previous = n
                                            .checked_sub(1)
                                            .filter(|_| {
                                                self.plan.loops.is_empty()
                                                    || !loop_regions::target(self.graph, n)
                                            })
                                            .map(|k| &self.graph.nodes[k].inst);
                                        image_forms::emit(t, &node.inst, previous)?;
                                        continue;
                                    }
                                    "V_INTERP_P1LL_F16" | "V_INTERP_P1LV_F16"
                                    | "V_INTERP_P2_F16" => {
                                        t.interpolate_half(&node.inst)?;
                                        continue;
                                    }
                                    "EXP" => proof.guard_export(t, n)?,
                                    _ => (),
                                }
                            }
                            if self.checked.is_some() && node.inst.name() == facts::firstlane::NAME
                            {
                                facts::firstlane::emit(t, &node.inst)?;
                                continue;
                            }
                            if self.peer_free && readcheck::coverage::project(t, &node.inst) {
                                continue;
                            }
                            if let Some(view) = &self.checked
                                && (view.load_buffer(t, &node.inst, n)?
                                    || view.issue(t, n, &node.inst))
                            {
                                continue;
                            }
                            if let Some((data, slots)) = &self.snapshot
                                && let Some(mut offset) = slots[n]
                            {
                                t.pixel_snapshot_load(&node.inst, *data, &mut offset)?;
                            } else {
                                t.inst(&node.inst)?;
                            }
                        }
                    }
                }
                Body::Loop(h) if let Some(live) = &self.live => {
                    live.loop_body(t, |t, again, done| {
                        self.scope(t, &self.plan.loops[h].body, Some(Targets { again, done }))
                    })?;
                }
                Body::Loop(h)
                    if let Some(r) =
                        self.coverage
                            .as_ref()
                            .and_then(|c| c.retirement)
                            .filter(|r| {
                                r.head == *h
                                    && !self.graph.nodes[r.head..r.exit].iter().any(|n| {
                                        n.inst.encoding().name == "ENC_SMEM"
                                            || image_forms::sampled(n.inst.name())
                                    })
                            }) =>
                {
                    let body: Vec<_> = self.graph.nodes.iter().map(|n| n.inst).collect();
                    r.emit(t, &body, &mut None, None)?;
                    let tag = t.cu((r.latch + 1) as u32);
                    t.st(self.exit, tag);
                }
                Body::Loop(h) => {
                    let [head, body, again, done] = [(); 4].map(|_| t.m.id());
                    t.m.emit_void(op::BRANCH, &[head]);
                    t.m.emit_void(op::LABEL, &[head]);
                    t.m.emit_void(op::LOOP_MERGE, &[done, again, 0]);
                    t.m.emit_void(op::BRANCH, &[body]);
                    t.m.emit_void(op::LABEL, &[body]);
                    self.scope(t, &self.plan.loops[h].body, Some(Targets { again, done }))?;
                    t.m.emit_void(op::LABEL, &[again]);
                    t.m.emit_void(op::BRANCH, &[head]);
                    t.m.emit_void(op::LABEL, &[done]);
                }
            }
            match &step.tail {
                Tail::End => {
                    if let Some(live) = &self.live {
                        live.report(t, live.fault);
                    }
                    t.m.emit_void(op::RETURN, &[]);
                }
                Tail::Go(edge) => self.edge(t, *edge, targets, join)?,
                Tail::Select { taken, fallthrough } => {
                    let Body::Nodes(nodes) = &step.body else {
                        return Err(stop("selection body"));
                    };
                    let n = *nodes.last().unwrap();
                    let cond = if let Some(live) = &self.live {
                        live.condition(t, n)?
                    } else {
                        t.branch_cond(&self.graph.nodes[n].inst)?
                    };
                    let [yes, no, merge] = [(); 3].map(|_| t.m.id());
                    t.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
                    t.m.emit_void(op::BRANCH_CONDITIONAL, &[cond, yes, no]);
                    for (label, edge) in [(yes, taken), (no, fallthrough)] {
                        t.m.emit_void(op::LABEL, &[label]);
                        self.edge(t, *edge, targets, merge)?;
                    }
                    t.m.emit_void(op::LABEL, &[merge]);
                    if matches!(taken, Edge::Enable(_)) || matches!(fallthrough, Edge::Enable(_)) {
                        t.m.emit_void(op::BRANCH, &[join]);
                    } else {
                        t.m.emit_void(op::UNREACHABLE, &[]);
                    }
                }
                Tail::Exits(cases) if self.live.is_some() => {
                    let tag = t.ld(self.exit);
                    for &(index, edge) in cases {
                        let selected = t.testk(op::I_EQUAL, tag, index as u32);
                        let [run, merge] = [(); 2].map(|_| t.m.id());
                        t.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
                        t.m.emit_void(op::BRANCH_CONDITIONAL, &[selected, run, merge]);
                        t.m.emit_void(op::LABEL, &[run]);
                        self.edge(t, edge, targets, merge)?;
                        t.m.emit_void(op::LABEL, &[merge]);
                    }
                    t.m.emit_void(op::BRANCH, &[join]);
                }
                Tail::Exits(cases) => {
                    let tag = t.ld(self.exit);
                    for &(index, edge) in cases {
                        let Edge::Enable(n) = edge else {
                            return Err(stop("nested exit"));
                        };
                        let selected = t.testk(op::I_EQUAL, tag, index as u32);
                        let bit = t.selk(selected, 1, 0);
                        t.st(self.enabled[n], bit);
                    }
                    t.m.emit_void(op::BRANCH, &[join]);
                }
            }
            t.m.emit_void(op::LABEL, &[join]);
        }
        t.m.emit_void(op::UNREACHABLE, &[]);
        Ok(())
    }

    fn edge(&self, t: &mut Tx, edge: Edge, targets: Option<Targets>, join: u32) -> Res<()> {
        let dest = match edge {
            Edge::Enable(n) => {
                let one = t.cu(1);
                t.st(self.enabled[n], one);
                join
            }
            Edge::Continue => targets.ok_or_else(|| stop("unscoped continue"))?.again,
            Edge::Break(n) => {
                let tag = t.cu(n as u32);
                t.st(self.exit, tag);
                targets.ok_or_else(|| stop("unscoped break"))?.done
            }
        };
        t.m.emit_void(op::BRANCH, &[dest]);
        Ok(())
    }
}
