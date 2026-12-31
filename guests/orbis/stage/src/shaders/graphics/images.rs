use super::{
    BTreeMap, Catalog, Options, Stage, Variant, dense_parameters, graphics_reachable, pixel_key,
    snapshot,
};
use relift_gpu_amdgpu::lower::{SampledInputs, lower_pixel_material};

mod forward;
mod joins;
mod live;
mod loop_recipe;

#[cfg(any(test, feature = "checked-pixel-rows"))]
impl snapshot::CheckedSampler {
    /// Private compiler only. Pair rows by descriptor ordinal and keep the
    /// projected code, launch, sites and module pinned together. No live draw.
    pub fn lower_pixel(
        words: &[u32],
        options: &Options,
        first_row: usize,
    ) -> Result<(relift_gpu_amdgpu::lower::CheckedPixel, Vec<Option<Self>>), String> {
        let mut code = Self::project(words, options)?;
        let (pixel, recipes) =
            relift_gpu_amdgpu::lower::CheckedPixel::with_sampler_recipes(&mut code, options)
                .map_err(|e| e.to_string())?;
        let mut rows = Vec::with_capacity(recipes.len());
        for (slot, recipe) in recipes.into_iter().enumerate() {
            let node = pixel.descriptors[slot].node;
            let row = first_row.checked_add(slot).ok_or("checked sampler row")?;
            rows.push(
                recipe
                    .map(|plan| Self::from_recipe(&code, options, node, row, plan))
                    .transpose()?,
            );
        }
        Ok((pixel, rows))
    }
}

#[derive(Clone, Copy)]
struct MaterialLaunch {
    pc: u64,
    mode: u32,
    users: u32,
    wide: bool,
    inputs: u32,
    declared: u32,
    colour: u32,
    depth_format: u32,
    computed: bool,
}

impl Catalog {
    /// With center and centroid enabled together the hardware may omit centroid unless
    /// optimization is off (Mesa d31140da, ac_nir_lower_ps_late.c:75).
    pub(super) fn sampled_center(
        &mut self,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
        pc: u64,
        data: &[u8],
        reason: String,
    ) -> Result<(), String> {
        let refuse = |name: &str| format!("{reason}; image: {name}");
        let (Some(&mode), Some(&rsrc), Some(&declared)) =
            (sh.get(&10), sh.get(&11), ctx.get(&0x1b6))
        else {
            return Err(refuse("launch fields"));
        };
        let users = ((rsrc >> 1) & 31) | ((rsrc >> 22) & 32);
        if sh.get(&8) != Some(&0) || sh.get(&9) != Some(&0) {
            return Err(refuse("program key"));
        }
        if super::super::ordinary_launch(mode, rsrc).is_err() {
            return Err(refuse("launch flags"));
        }
        if users == 1 || users > 32 {
            return Err(refuse("users"));
        }
        if mode & 0x8ff000 != 0xc0000 {
            return Err(refuse("float mode"));
        }
        let wide = declared & 0x8000 == 0;
        let inputs = ctx.get(&0x1b4).copied().unwrap_or_default();
        let paired = inputs & 6 == 6 || inputs & 0x60 == 0x60;
        if paired && declared & 0x4000 == 0 {
            return Err(refuse("centroid requires BC_OPTIMIZE_DISABLE"));
        }
        let declared = declared & if paired { !0xc000 } else { !0x8000 };
        if declared & !63 != 0 {
            return Err(refuse("SPI_PS_IN_CONTROL flags"));
        }
        if declared > 31 {
            return Err(refuse("parameter count"));
        }
        let (&ena, &inputs) = ctx
            .get(&0x1b3)
            .zip(ctx.get(&0x1b4))
            .ok_or_else(|| refuse("input fields"))?;
        if ena != inputs {
            return Err(refuse("sampled ENA/ADDR mismatch"));
        }
        if !SampledInputs::valid(inputs) {
            return Err(refuse("sampled I/J or unsupported launch field"));
        }
        let depth_format = ctx.get(&0x1c4).copied().ok_or_else(|| refuse("depth"))?;
        let Some(colour) = ctx.get(&0x1c5).copied() else {
            return Err(refuse("color format"));
        };
        if ctx.get(&0x1b8).is_none_or(|b| b & !(1 << 24) != 0) {
            return Err(refuse("barycentric"));
        }
        let (code, program) = graphics_reachable(data).map_err(|_| refuse("decode"))?;
        let loads = program.iter().any(|i| i.encoding().name == "ENC_SMEM");
        let image = program.iter().any(|i| i.encoding().name.contains("MIMG"));
        if users == 0 {
            if image || loads {
                return Err(refuse("zero users require resource-free arithmetic"));
            }
            if inputs != 2 || colour != 4 || declared == 0 || depth_format != 0 {
                return Err(refuse(
                    "resource-free arithmetic requires linked center color",
                ));
            }
        } else if !loads {
            return Err(refuse("no SMEM"));
        }
        if !image
            && declared == 0
            && colour == 4
            && super::frozen_scalar(&code, &program, users, mode).is_ok()
        {
            return Err(refuse("no ordinary sample"));
        }
        if image
            && !program.iter().any(|i| {
                i.name().starts_with("IMAGE_SAMPLE")
                    || i.name().starts_with("IMAGE_GATHER4")
                    || matches!(
                        i.name(),
                        "IMAGE_LOAD" | "IMAGE_LOAD_MIP" | "IMAGE_GET_RESINFO" | "IMAGE_GET_LOD"
                    )
            })
        {
            return Err(refuse("no ordinary sample"));
        }
        let wqm = if wide { "S_WQM_B64" } else { "S_WQM_B32" };
        let reason = if program.iter().any(|i| i.name() == wqm) {
            reason
        } else {
            refuse(if wide { "no wide WQM" } else { "no narrow WQM" })
        };
        let launch = MaterialLaunch {
            pc,
            mode,
            users,
            wide,
            inputs,
            declared,
            colour,
            depth_format,
            computed: false,
        };
        let Err(old) = self.sampled_original(launch, code.clone(), program.clone(), reason) else {
            return Ok(());
        };
        if ![
            " sampler",
            "split source image",
            "computed descriptor image",
            "unavailable scalar image",
            "image scalar write to frozen resource",
        ]
        .iter()
        .any(|reason| old.contains(reason))
        {
            return Err(old);
        }
        self.sampled_material(
            MaterialLaunch {
                computed: true,
                ..launch
            },
            code,
            program,
            old,
            false,
        )
    }

    fn sampled_original(
        &mut self,
        launch: MaterialLaunch,
        code: Vec<u32>,
        program: Vec<super::Inst>,
        reason: String,
    ) -> Result<(), String> {
        let MaterialLaunch { inputs, wide, .. } = launch;
        if !program.iter().any(|i| i.name().starts_with("S_QUADMASK_")) {
            return self.sampled_material(launch, code, program, reason, false);
        }
        let Err(reason) =
            self.sampled_material(launch, code.clone(), program.clone(), reason, false)
        else {
            return Ok(());
        };
        let Ok(folded) = super::quad_sampler::fold(&program, inputs, wide) else {
            return Err(reason);
        };
        self.sampled_material(
            launch,
            code,
            folded.into_owned(),
            format!("{reason}; image: proved zero quad"),
            true,
        )
    }

    fn sampled_material(
        &mut self,
        launch: MaterialLaunch,
        code: Vec<u32>,
        program: Vec<super::Inst>,
        mut reason: String,
        folded: bool,
    ) -> Result<(), String> {
        let MaterialLaunch {
            pc,
            mode,
            users,
            wide,
            inputs,
            declared,
            colour,
            depth_format,
            computed,
        } = launch;
        let spills = relift_gpu_amdgpu::lower::project_pixel_lanes(&program, users, wide)
            .ok()
            .flatten();
        let mut rewrite = folded || spills.is_some();
        let mut program = spills.unwrap_or(program);
        for i in &mut program {
            rewrite |= relift_gpu_amdgpu::lower::normalize_pixel_wait(i)
                .map_err(|e| format!("{reason}; image: {e}"))?;
        }
        let mut projected = rewrite.then(|| {
            program
                .iter()
                .flat_map(|i| i.raw[..i.words()].iter().copied())
                .collect::<Vec<_>>()
        });
        let retirement =
            live::project(&program, wide).map_err(|e| format!("{reason}; image: {e}"))?;
        let terminal = retirement.is_some();
        let program = if let Some(p) = retirement {
            projected = Some(
                p.iter()
                    .flat_map(|i| i.raw[..i.words()].iter().copied())
                    .collect::<Vec<_>>(),
            );
            p
        } else {
            program
        };
        let recipes =
            loop_recipe::project(&program).map_err(|e| format!("{reason}; image: {e}"))?;
        let program = if recipes.is_some() {
            reason.push_str(if wide {
                "; image: branch backward or unresolved"
            } else {
                "; image: Wave32 forward branch"
            });
            program
        } else if program.iter().any(|i| i.name().contains("BRANCH")) {
            if !wide {
                return Err(format!("{reason}; image: Wave32 forward branch"));
            }
            reason.push_str("; image: branch");
            let p = forward::project(&program).map_err(|e| format!("{reason}; image: {e}"))?;
            projected = Some(
                p.iter()
                    .flat_map(|i| i.raw[..i.words()].iter().copied())
                    .collect::<Vec<_>>(),
            );
            p
        } else {
            program
        };
        let refuse = |name: &str| format!("{reason}; image: {name}");
        let exports: Vec<_> = program
            .iter()
            .copied()
            .filter(|i| i.name() == "EXP")
            .collect();
        let mrtz = exports.iter().any(|i| i.field("TGT") == Some(8));
        if !mrtz && colour == 0 && depth_format == 0 {
            return Err(refuse("color format"));
        }
        let mask =
            relift_gpu_amdgpu::lower::material_exports(&exports, colour).map_err(|e| refuse(&e))?;
        if depth_format != u32::from(mrtz) {
            return Err(refuse("MRTZ format conflicts with SPI_SHADER_Z_FORMAT"));
        }
        let SampledInputs {
            channels,
            flat,
            packed,
        } = SampledInputs::prove(&program, declared, inputs).map_err(refuse)?;
        let params =
            dense_parameters(&channels, declared).ok_or_else(|| refuse("sparse parameters"))?;
        let snapshot = if users == 0 {
            if flat != 0 || packed != 0 || mask != 15 || terminal || recipes.is_some() {
                return Err(refuse(
                    "resource-free arithmetic needs plain center inputs and RGBA",
                ));
            }
            Ok(snapshot::Plan::default())
        } else if computed {
            if terminal {
                return Err(refuse("computed descriptor needs nonterminal path"));
            }
            snapshot::prove_samplers(recipes.as_deref().unwrap_or(&program), users, wide)
        } else {
            snapshot::prove_images(recipes.as_deref().unwrap_or(&program), users, wide)
        };
        let mut plan = match snapshot {
            Ok(plan) => plan,
            Err(e)
                if !computed
                    && recipes.is_none()
                    && wide
                    && projected.is_some()
                    && program.iter().any(|i| {
                        matches!(i.name(), "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
                    })
                    && (e.ends_with(" image") || e.ends_with(" sampler")) =>
            {
                let split = joins::split(&program)
                    .map_err(|stop| format!("{reason}; image: {e}; {stop}"))?;
                let plan = snapshot::prove_images(&split, users, wide).map_err(|stop| {
                    format!("{reason}; image: {e}; image descriptor arm: {stop}")
                })?;
                projected = Some(
                    split
                        .iter()
                        .flat_map(|i| i.raw[..i.words()].iter().copied())
                        .collect(),
                );
                plan
            }
            Err(e) => return Err(refuse(&e)),
        };
        plan.flat_params = flat;
        plan.check_sampled_launch(inputs, wide).map_err(refuse)?;
        let loads: Vec<_> = plan.loads.iter().map(|l| l.frozen).collect();
        let link = if declared == 0 {
            0
        } else {
            256 | (declared << 19) | params
        };
        let scalar = plan.samples.is_empty();
        let resources = if scalar { 0 } else { (1 << 31) | 1024 | 16 | 2 };
        let requirements = resources | (1 << 30) | link | 8192;
        let requirements = requirements | if colour > 15 { 512 } else { 0 };
        let quad = program.iter().any(|i| i.encoding().name.contains("DPP"))
            || relift_gpu_amdgpu::lower::pixel_mask_flow(&program, wide)
                .iter()
                .flatten()
                .any(|step| step.quad());
        if users == 0 && quad {
            return Err(refuse(
                "resource-free arithmetic requires independent lanes",
            ));
        }
        let requirements = requirements | if quad { 2048 } else { 0 };
        let (mode, clamp) = pixel_key(mode, requirements);
        let mut options = Options::graphics(Stage::Pixel, users, inputs);
        options.float_mode = 0xc0;
        options.ieee = false;
        options.wave64 = wide;
        options.dx10_clamp = clamp;
        options.color_format = colour;
        options.combined_sampler = true;
        options.ps_live_inputs = (declared == 0).then_some(inputs & 0x4700);
        let (spv, slots, discard, unit_samples) = lower_pixel_material(
            projected.as_deref().unwrap_or(&code),
            &options,
            &loads,
            &plan.samples,
        )
        .map_err(|e| format!("{reason}; image: {e}"))?;
        plan.unit_depth_samples = unit_samples;
        plan.retain_slots(&slots);
        if inputs == 0x302
            && declared != 0
            && matches!(colour, 4 | 5)
            && plan.starts_with_array_fetch()
        {
            return Err(refuse("linked array fetch requires bounded coordinates"));
        }
        if scalar && discard {
            return Err(refuse("scalar material discard"));
        }
        if terminal && !discard {
            return Err(refuse("coverage exit without live reduction"));
        }
        if discard && plan.draw_paths() {
            return Err(refuse("coverage requires unconditional snapshot paths"));
        }
        let requirements = requirements | if discard { 16384 } else { 0 };
        if packed != 0 {
            self.packed_inputs.insert(code.clone(), packed);
        }
        self.arithmetic_channels.insert(code.clone(), channels);
        let key = Variant {
            stage: 1,
            code,
            users,
            mode,
            inputs,
            colour,
            depth_format,
            wave: if wide { 64 } else { 32 },
            requirements,
            raw: None,
            raw_quads: 0,
            indirect: None,
            multiplier: None,
            tables: None,
        };
        if colour != 4 || mask != 15 {
            self.sampled_masks.insert(key.clone(), mask);
        }
        self.record(key, pc, spv, (users != 0).then_some(plan));
        Ok(())
    }
}
