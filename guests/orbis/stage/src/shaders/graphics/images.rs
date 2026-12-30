use super::{BTreeMap, Catalog, Options, Stage, Variant, dense_parameters, graphics_reachable, pixel_key, record_channels, snapshot};
use relift_gpu_amdgpu::lower::lower_pixel_images;

impl Catalog {
    pub(super) fn sampled_center(
        &mut self,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
        pc: u64,
        data: &[u8],
        reason: String,
    ) -> Result<(), String> {
        let refuse = |name: &str| format!("{reason}; image: {name}");
        let (Some(&mode), Some(&rsrc), Some(&declared)) = (sh.get(&10), sh.get(&11), ctx.get(&0x1b6)) else {
            return Err(refuse("launch fields"));
        };
        let users = ((rsrc >> 1) & 31) | ((rsrc >> 22) & 32);
        if sh.get(&8) != Some(&0) || sh.get(&9) != Some(&0) {
            return Err(refuse("program key"));
        }
        if super::super::ordinary_launch(mode, rsrc).is_err() {
            return Err(refuse("launch flags"));
        }
        if !(2..=32).contains(&users) {
            return Err(refuse("users"));
        }
        if mode & 0x8ff000 != 0xc0000 {
            return Err(refuse("float mode"));
        }
        if declared != 1 {
            return Err(refuse("wave or parameter count"));
        }
        if ctx.get(&0x1b3) != Some(&2) || ctx.get(&0x1b4) != Some(&2) {
            return Err(refuse("center inputs"));
        }
        if ctx.get(&0x1c4) != Some(&0) {
            return Err(refuse("depth"));
        }
        if ctx.get(&0x1c5) != Some(&4) {
            return Err(refuse("color format"));
        }
        if ctx.get(&0x1b8).is_none_or(|b| b & !(1 << 24) != 0) {
            return Err(refuse("barycentric"));
        }
        let (code, program) = graphics_reachable(data).map_err(|_| refuse("decode"))?;
        if !program.iter().any(|i| i.encoding().name == "ENC_SMEM") {
            return Err(refuse("no SMEM"));
        }
        if !program.iter().any(|i| matches!(i.name(), "IMAGE_SAMPLE" | "IMAGE_SAMPLE_B")) {
            return Err(refuse("no ordinary sample"));
        }
        if !program.iter().any(|i| i.name() == "S_WQM_B64") {
            return Err(refuse("no wide WQM"));
        }
        if program.iter().any(|i| i.name().contains("BRANCH")) {
            return Err(refuse("branch"));
        }
        let mut channels = [0; 4];
        for i in program.iter().filter(|i| i.name() == "V_INTERP_P2_F32") {
            if i.field("ATTR") != Some(0) {
                return Err(refuse("nonzero PARAM"));
            }
            record_channels(&mut channels, 0, 1 << (i.raw[0] >> 8 & 3));
        }
        let Some(params) = dense_parameters(&channels, declared) else {
            return Err(refuse("missing PARAM0"));
        };
        let plan = snapshot::prove_images(&program, users).map_err(|e| format!("{reason}; image: {e}"))?;
        let loads: Vec<_> = plan.loads.iter().map(|l| l.frozen).collect();
        let requirements = (1 << 31) | (1 << 30) | (declared << 19) | params | 8192 | 1024 | 256 | 16 | 2;
        let (mode, clamp) = pixel_key(mode, requirements);
        let mut options = Options::graphics(Stage::Pixel, users, 2);
        options.float_mode = 0xc0;
        options.ieee = false;
        options.wave64 = true;
        options.dx10_clamp = clamp;
        options.color_format = 4;
        options.combined_sampler = true;
        let spv = lower_pixel_images(&code, &options, &loads, &plan.samples)
            .map_err(|e| format!("{reason}; image: {e}"))?;
        self.arithmetic_channels.insert(code.clone(), channels);
        let key = Variant {
            stage: 1,
            code,
            users,
            mode,
            inputs: 2,
            colour: 4,
            depth_format: 0,
            wave: 64,
            requirements,
            raw: None,
            raw_quads: 0,
            indirect: None,
            multiplier: None,
            tables: None,
        };
        self.record(key, pc, spv, Some(plan));
        Ok(())
    }
}