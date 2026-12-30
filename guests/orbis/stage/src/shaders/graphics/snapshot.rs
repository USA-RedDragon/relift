#[cfg(any(test, feature = "checked-pixel-rows"))]
mod checked_sampler;
mod scalar;
#[cfg(any(test, feature = "checked-pixel-rows"))]
pub use checked_sampler::{CheckedSampler, emit_checked_sampler};

use super::Inst;
use relift_gpu_amdgpu::cfg::Layout;
use relift_gpu_amdgpu::lower::{
    BallotCompare, BallotInput, DiscardSnapshotGuard, MAX_SNAPSHOT_IMAGES, MAX_SNAPSHOT_WORDS,
    MAX_STRUCTURED_SITES, MAX_STRUCTURED_WORDS, pixel_discard_snapshot_guard,
};
use std::fmt::{self, Write};

#[derive(Clone, Copy, Default, Eq, PartialEq)]
struct Guard {
    source: u32,
    value: u32,
    equal: bool,
}

#[derive(Eq, PartialEq)]
pub(super) struct Load {
    pub(super) frozen: relift_gpu_amdgpu::lower::FrozenLoad,
    root: u32,
    words: u32,
    byte_offset: u32,
    index: u32,
    shift: u32,
    guard: Guard,
    inner: Guard,
    buffer: bool,
}

#[derive(Clone, Copy, Eq, PartialEq)]
struct Comparison {
    op: u32,
    left: (u32, u32),
    right: (u32, u32),
}

#[derive(Default, Eq, PartialEq)]
pub(super) struct Plan {
    scalar: scalar::Graph,
    computed: std::collections::BTreeMap<u32, [u32; 4]>,
    image_ids: std::collections::BTreeMap<u32, [u32; 8]>,
    predicates: Vec<Vec<Comparison>>,
    paths: Vec<Vec<Guard>>,
    sample_paths: Vec<usize>,
    pub(super) loads: Vec<Load>,
    pub(super) samples: Vec<[u32; 2]>,
    pub(super) inline: Vec<[u32; 4]>,
    dimensions: Vec<u32>,
    word3: Vec<Option<u32>>,
    lod_slots: Vec<bool>,
    depth_slots: Vec<bool>,
    clamp_slots: Vec<bool>,
    guarded_slots: Vec<bool>,
    pub(super) flat_params: u32,
    pub(super) unit_depth_samples: bool,
}

mod draw_path;
mod sampler;

impl Plan {
    pub(super) fn check_sampled_launch(&self, inputs: u32, wide: bool) -> Result<(), &'static str> {
        const SAMPLE: u8 = 1;
        const CLAMP: u8 = 2;
        const LOAD: u8 = 4;
        const QUERY: u8 = 8;
        const COMPARE: u8 = 16;
        const VIEWS: [u8; 8] = [
            SAMPLE,
            SAMPLE | CLAMP | LOAD | QUERY | COMPARE,
            SAMPLE | CLAMP | LOAD,
            SAMPLE,
            0,
            SAMPLE | CLAMP | LOAD,
            0,
            0,
        ];
        for (slot, &dim) in self.dimensions.iter().enumerate() {
            let mut access = if self.samples[slot][1] == u32::MAX {
                LOAD
            } else if self.lod_slots[slot] {
                QUERY
            } else if self.depth_slots[slot] {
                COMPARE
            } else {
                SAMPLE
            };
            if self.clamp_slots[slot] {
                access |= CLAMP;
            }
            if VIEWS[dim as usize] == 0 {
                return Err("unsupported image view dimension");
            }
            if access & !VIEWS[dim as usize] != 0 {
                return Err("image access incompatible with view dimension");
            }
            let plain = access == SAMPLE || inputs == 2 && access == (SAMPLE | CLAMP);
            if !wide && (dim != 1 || !plain) {
                return Err("Wave32 extended image");
            }
        }
        Ok(())
    }

    pub(super) fn retain_slots(&mut self, slots: &[usize]) {
        fn retain<T: Copy>(values: &mut Vec<T>, slots: &[usize]) {
            for (dst, &src) in slots.iter().enumerate() {
                values[dst] = values[src];
            }
            values.truncate(slots.len());
        }
        retain(&mut self.samples, slots);
        retain(&mut self.dimensions, slots);
        retain(&mut self.word3, slots);
        retain(&mut self.lod_slots, slots);
        retain(&mut self.depth_slots, slots);
        retain(&mut self.clamp_slots, slots);
        retain(&mut self.guarded_slots, slots);
        if !self.sample_paths.is_empty() {
            retain(&mut self.sample_paths, slots);
        }
    }

    pub(super) fn starts_with_array_fetch(&self) -> bool {
        self.dimensions.first() == Some(&5) && self.samples[0][1] == u32::MAX
    }

    pub(super) fn draw_paths(&self) -> bool {
        !self.paths.is_empty()
    }

    pub(super) fn word_count(&self) -> u32 {
        self.loads.iter().map(|l| l.words).sum()
    }
    pub(super) fn extended(&self) -> bool {
        self.samples.len() > 4 || self.word_count() > 128
    }
    pub(super) fn emit_samples(&self, c: &mut String, row: usize) -> fmt::Result {
        let count = self.samples.len();
        if self.extended() {
            let words = self.word_count();
            write!(
                c,
                "    {{ .row = {row}, .version = 8, .shadow_words = {words}, .load_count = {count},"
            )?;
            if count == 0 {
                return writeln!(c, " }},");
            }
            writeln!(c, " .extended_samples = (const rl_orbis_sample[]){{")?;
        } else {
            writeln!(
                c,
                "    {{ .row = {row}, .version = 7, .load_count = {count}, .samples = {{"
            )?;
        }
        for (slot, ([image, sampler], dim)) in self.samples.iter().zip(&self.dimensions).enumerate()
        {
            if let Some([a, b, d, e]) = self.inline.get(slot) {
                writeln!(
                    c,
                    "        {{ .image_sgpr = {image}, .dimension = {dim}, .inline_sampler = {{ {a}u, {b}u, {d}u, {e}u }}, .constant_sampler = true }},"
                )?;
                continue;
            }
            let usage = if self.depth_slots[slot] {
                ", .depth_compare = true"
            } else if self.lod_slots[slot] {
                ", .query_lod = true"
            } else {
                ""
            };
            let clamp = if self.clamp_slots[slot] {
                ", .lod_clamp = true"
            } else {
                ""
            };
            let path = match self.sample_paths.get(slot) {
                Some(&id) if id != 0 => format!(", .path_id = {id}"),
                _ => String::new(),
            };
            let skipped = if self.guarded_slots[slot] {
                ", .allow_skipped = 1"
            } else {
                ""
            };
            let image = self.image_initializer(*image);
            if let Some([a, b, d, e]) = self.computed.get(sampler) {
                writeln!(
                    c,
                    "        {{ .image_sgpr = {image}, .dimension = {dim}, .computed_sampler = true, .inline_sampler = {{ {a}u, {b}u, {d}u, {e}u }}{usage}{clamp}{path} }},"
                )?;
                continue;
            }
            if let Some(word) = self.word3[slot] {
                writeln!(
                    c,
                    "        {{ .image_sgpr = {image}, .dimension = {dim}, .inline_sampler = {{ {sampler}u, 0, 0, {word}u }}, .literal_word3 = true{usage}{skipped} }},"
                )?;
                continue;
            }
            writeln!(
                c,
                "        {{ .image_sgpr = {image}, .dimension = {dim}, .inline_sampler = {{ {sampler}u }}{usage}{clamp}{skipped}{path} }},"
            )?;
        }
        writeln!(c, "    }} }},")
    }
    pub(super) fn emit(&self, c: &mut String, row: usize) -> Result<String, fmt::Error> {
        writeln!(
            c,
            "static const rl_orbis_pixel_load pixel_loads{row}[] = {{"
        )?;
        for l in &self.loads {
            let g = l.guard;
            let inner = l.inner;
            let suffix = if inner.source == 0 {
                String::new()
            } else {
                format!(
                    ", {}, {}, {}",
                    inner.source,
                    inner.value,
                    u32::from(inner.equal)
                )
            };
            writeln!(
                c,
                "    {{ {}, {}, {}, {}, {}, {}, {}, {}, {}{suffix} }},",
                l.root,
                l.words,
                l.byte_offset,
                l.index,
                l.shift,
                g.source,
                g.value,
                u32::from(g.equal),
                l.buffer
            )?;
        }
        writeln!(c, "}};")?;
        let mut predicates = self.scalar.emit(c, row)?;
        if self.unit_depth_samples {
            predicates.push_str(", .unit_depth_samples = true");
        }
        if !self.predicates.is_empty() {
            writeln!(
                c,
                "static const rl_orbis_pixel_predicate pixel_predicates{row}[] = {{"
            )?;
            for terms in &self.predicates {
                writeln!(c, "    {{ .terms = {{")?;
                for term in terms {
                    let (a, x) = term.left;
                    let (b, y) = term.right;
                    writeln!(c, "        {{ {}, {a}, {b}, {x}u, {y}u }},", term.op)?;
                }
                writeln!(c, "    }} }},")?;
            }
            writeln!(c, "}};")?;
            write!(
                predicates,
                ", .pixel_predicates = pixel_predicates{row}, .pixel_predicate_count = {}",
                self.predicates.len()
            )?;
        }
        let paths = self.emit_paths(c, row)?;
        let flat = if self.flat_params == 0 {
            String::new()
        } else {
            format!(", .flat_params = {}u", self.flat_params)
        };
        Ok(format!(
            ", .pixel_loads = pixel_loads{row}, .pixel_load_count = {}{flat}{predicates}{paths}",
            self.loads.len()
        ))
    }
}

#[derive(Clone, Copy, Default, Eq, PartialEq)]
struct Source {
    id: u32,
    site: usize,
    shift: u32,
    pending: bool,
    lane_mask: bool,
    literal: Option<u32>,
    moved: Option<u32>,
}

struct State([Source; 108], bool);
impl State {
    fn freeze(&self, cmp: &BallotCompare) -> Result<Comparison, String> {
        let operand = |input| match input {
            BallotInput::Register(r) => self.span(r, 1).map(|id| (id, 0)),
            BallotInput::Bits(bits) => Ok((0, bits)),
        };
        Ok(Comparison {
            op: cmp.op,
            left: operand(cmp.inputs[0])?,
            right: operand(cmp.inputs[1])?,
        })
    }

    fn read(&self, reg: u32) -> Result<Source, String> {
        match self.0.get(reg as usize) {
            Some(v) if self.1 && v.lane_mask => {
                Err("pixel snapshot wave or packed quad mask used as data".into())
            }
            Some(v) if !v.lane_mask && v.id != 0 && !v.pending => Ok(*v),
            _ => Err("pixel snapshot unavailable scalar".into()),
        }
    }
    fn span(&self, reg: u32, n: u32) -> Result<u32, String> {
        let first = self.read(reg)?;
        if first.id >= scalar::BASE {
            return Err("pixel snapshot computed descriptor".into());
        }
        for j in 0..n {
            let v = self.read(reg + j)?;
            if v.shift != 0 || v.id != first.id + j || v.site != first.site {
                return Err("pixel snapshot split source".into());
            }
        }
        Ok(first.id)
    }
    fn write(&mut self, reg: u32, n: u32) -> Result<&mut [Source], String> {
        let out = self
            .0
            .get_mut(reg as usize..(reg + n) as usize)
            .ok_or("pixel snapshot destination")?;
        if out.iter().any(|v| v.pending) {
            return Err("pixel snapshot pending overwrite".into());
        }
        Ok(out)
    }
}

pub(super) fn prove(program: &[Inst], users: u32) -> Result<Plan, String> {
    prove_impl(program, users, None, None, false, None, None)
}

pub(super) fn prove_constant_sampler(program: &[Inst], users: u32) -> Result<Plan, String> {
    prove_impl(program, users, None, None, true, None, None)
}

pub(super) fn prove_join(
    program: &[Inst],
    users: u32,
    pair: &mut [u32; 2],
) -> Result<Plan, String> {
    prove_impl(program, users, None, None, false, Some(pair), None)
}

pub(super) fn prove_discard(program: &[Inst], users: u32, wide: bool) -> Result<Plan, String> {
    if let Some(g) = pixel_discard_snapshot_guard(program, wide).map_err(|e| e.to_string())? {
        return prove_impl(
            &program[..g.exit],
            users,
            Some(wide),
            Some(&g),
            false,
            None,
            None,
        );
    }
    let layout = Layout::new(program).ok_or("pixel snapshot layout")?;
    let end = (0..program.len())
        .find(|&k| layout.target(k).is_some())
        .unwrap_or(program.len());
    if program[end..]
        .iter()
        .any(|i| i.encoding().name == "ENC_SMEM" || i.encoding().name.contains("MIMG"))
    {
        return Err("pixel discard branch-dependent snapshot read".into());
    }
    prove_impl(&program[..end], users, Some(wide), None, false, None, None)
}

pub(super) fn prove_frozen(program: &[Inst], users: u32) -> Result<Plan, String> {
    let plan = prove_images(program, users, true)?;
    if !plan.samples.is_empty() {
        return Err("structured scalar snapshot with images".into());
    }
    Ok(plan)
}

#[derive(Clone, Copy, PartialEq)]
enum ImagePass {
    Original,
    Scalar,
    Sampler,
}

pub(super) fn prove_samplers(program: &[Inst], users: u32, wide: bool) -> Result<Plan, String> {
    prove_impl(
        program,
        users,
        None,
        None,
        false,
        None,
        Some((wide, ImagePass::Sampler)),
    )
}

pub(super) fn prove_images(program: &[Inst], users: u32, wide: bool) -> Result<Plan, String> {
    prove_impl(
        program,
        users,
        None,
        None,
        false,
        None,
        Some((wide, ImagePass::Original)),
    )
    .or_else(|old| {
        prove_impl(
            program,
            users,
            None,
            None,
            false,
            None,
            Some((wide, ImagePass::Scalar)),
        )
        .map_err(|new| {
            if old == new {
                old
            } else {
                format!("{old}; scalar: {new}")
            }
        })
    })
}

fn prove_impl(
    program: &[Inst],
    users: u32,
    discard_wave64: Option<bool>,
    region: Option<&DiscardSnapshotGuard>,
    level_zero: bool,
    mut join_pair: Option<&mut [u32; 2]>,
    image: Option<(bool, ImagePass)>,
) -> Result<Plan, String> {
    let extended = image.is_some_and(|(_, pass)| pass != ImagePass::Original);
    let computed = image.is_some_and(|(_, pass)| pass == ImagePass::Sampler);
    let image_wave64 = image.map(|(wide, _)| wide);
    let images = image_wave64.is_some();
    let mask_flow =
        image_wave64.map(|wide| relift_gpu_amdgpu::lower::pixel_mask_flow(program, wide));
    let narrow = image_wave64 == Some(false);
    let mask_words = if narrow { 1 } else { 2 };
    let discard = discard_wave64.is_some();
    if users > 32 {
        return Err("pixel snapshot user count".into());
    }
    let layout = Layout::new(program).ok_or("pixel snapshot layout")?;
    let mut state = State([Source::default(); 108], images);
    for r in 0..users {
        state.0[r as usize].id = r + 1;
    }
    let mut plan = Plan::default();
    let mut cursor = 0;
    let mut condition = None;
    let mut bypasses: Vec<(usize, [Source; 108], u128)> = Vec::new();
    let comparisons: std::collections::BTreeMap<_, _> = region
        .into_iter()
        .flat_map(|g| g.ballots.values().flatten())
        .map(|cmp| (cmp.site, cmp))
        .collect();
    let integer_chain = discard_wave64 == Some(true)
        && program.iter().any(|i| {
            matches!(i.name(), "S_ADD_I32" | "S_AND_B32" | "S_LSHL_B32")
                && matches!(i.field("SDST"), Some(106 | 107))
                && matches!(i.field("SSRC0"), Some(106 | 107))
        });
    let mut post_exit = u32::MAX;
    let mut frozen = std::collections::BTreeMap::new();
    let mut lod_joins = std::collections::BTreeSet::new();
    let mut inner = Guard::default();
    let mut parents = Vec::new();
    let mut path = Vec::<Guard>::new();
    let mut guard = Guard::default();
    let mut guarded_start = 0;
    let joined = join_pair.is_some();
    let mut whole = false;
    let transparent = region.is_some_and(|g| !g.bypasses.values().any(|&(loads, _)| loads));
    for (k, i) in program.iter().enumerate() {
        while bypasses.last().is_some_and(|&(end, _, _)| end == k) {
            let (_, incoming, writes) = bypasses.pop().ok_or("pixel snapshot join")?;
            for (r, (v, old)) in state.0.iter_mut().zip(incoming).enumerate() {
                if lod_joins.contains(&k) {
                    v.pending |= old.pending;
                }
                if *v != old || writes & (1 << r) != 0 {
                    if v.pending || old.pending {
                        return Err("pixel snapshot pending join".into());
                    }
                    *v = Source::default();
                }
            }
            (guard, inner, guarded_start) = parents.pop().ok_or("pixel snapshot parent guard")?;
            if images {
                path.pop().ok_or("image path join")?;
            }
            condition = None;
            plan.scalar.forget_exec();
        }
        if let Some(cmp) = comparisons.get(&k) {
            frozen.insert(k, state.freeze(cmp)?);
        }
        let [w, z, ..] = i.raw;
        let dst = w >> 16 & 127;
        let a = w & 255;
        let b = w >> 8 & 255;
        let name = i.name();
        if let Some(step) = mask_flow.as_ref().and_then(|flow| flow[k]) {
            state.write(step.dst, step.words)?.fill(Source::default());
            condition = None;
            continue;
        }
        if extended && plan.scalar.step(i, &mut state, &mut condition, narrow)? {
            continue;
        }
        match name {
            "S_NOP" | "S_INST_PREFETCH" | "EXP" => (),
            "S_ENDPGM" if k + 1 == program.len() => (),
            "S_ENDPGM"
                if bypasses.last().is_some_and(|(end, _, _)| *end == k + 1)
                    && !state.0.iter().any(|s| s.pending) =>
            {
                let (_, incoming, _) = bypasses.pop().ok_or("pixel snapshot bypass")?;
                parents.pop();
                state.0 = incoming;
                plan.scalar.forget_exec();
                guard.equal = !guard.equal;
                condition = None;
            }
            "S_WAITCNT" => {
                if w & 0x3f00 == 0 {
                    for v in &mut state.0 {
                        v.pending = false;
                    }
                }
            }
            _ if transparent && i.encoding().name.contains("SOPC") => (),
            "S_CSELECT_B64" if joined => {
                state.write(dst, 2)?.fill(Source::default());
            }
            "S_BITCMP1_B32" if let Some(pair) = join_pair.take() => {
                let bit =
                    super::indirect::guard_constant(i, b).ok_or("pixel snapshot bit index")?;
                *pair = [state.span(a, 1)?, 1 << (bit & 31)];
            }
            "S_WQM_B64" if joined && dst == 126 => {
                whole = true;
                condition = None;
            }
            "S_AND_B32" if whole && let Some(pair) = join_pair.as_deref_mut() => {
                let mask =
                    super::indirect::guard_constant(i, b).ok_or("pixel snapshot AND mask")?;
                *pair = [state.span(a, 1)?, mask];
                state.write(dst, 1)?[0] = Source::default();
            }
            "S_CMP_LG_U32" if join_pair.take().is_some() => (),
            "S_CMP_EQ_U32" if let Some(pair) = join_pair.take() => {
                *pair = match (a, b) {
                    (128..=208 | 240..=248, reg) | (reg, 128..=208 | 240..=248) => {
                        [state.span(reg, 1)?, 0]
                    }
                    _ => [state.span(a, 1)?, state.span(b, 1)?],
                };
            }
            "S_CMP_EQ_U32" | "S_CMP_LG_U32" => {
                let (reg, code) = if a < 108 { (a, b) } else { (b, a) };
                let source = state.span(reg, 1)?;
                let value = match code {
                    128..=192 => code - 128,
                    193..=208 => 192u32.wrapping_sub(code),
                    255 if i.words() == 2 => z,
                    _ => return Err("pixel snapshot comparison".into()),
                };
                condition = Some(Guard {
                    source,
                    value,
                    equal: name == "S_CMP_EQ_U32",
                });
            }
            "S_ANDN2_B64" | "S_ANDN2_B32" if region.is_some() => {
                if dst != 126 {
                    state
                        .write(dst, if name == "S_ANDN2_B64" { 2 } else { 1 })?
                        .fill(Source::default());
                }
                condition = None;
            }
            "S_BRANCH" if images => {
                let (end, other, _) = bypasses
                    .last_mut()
                    .ok_or("image alternative without guard")?;
                if *end != k + 1 || state.0.iter().any(|s| s.pending) {
                    return Err("image alternative entry or pending read".into());
                }
                *end = layout
                    .target(k)
                    .filter(|&j| j > k + 1 && j < program.len())
                    .ok_or("image alternative join")?;
                std::mem::swap(other, &mut state.0);
                plan.scalar.forget_exec();
                let active = if bypasses.len() == 1 {
                    &mut guard
                } else {
                    &mut inner
                };
                active.equal = !active.equal;
                let current = path.last_mut().ok_or("image alternative path")?;
                current.equal = !current.equal;
                guarded_start = cursor;
                condition = None;
            }
            "S_BRANCH" if region.is_some() => {
                let [(end, other, _)] = bypasses.as_mut_slice() else {
                    return Err("pixel snapshot alternative depth".into());
                };
                if *end != k + 1 || guard.source == 0 || state.0.iter().any(|s| s.pending) {
                    return Err("pixel snapshot alternative guard or pending read".into());
                }
                *end = *region
                    .and_then(|g| g.alternatives.get(&k))
                    .ok_or("pixel snapshot alternative join")?;
                std::mem::swap(other, &mut state.0);
                guarded_start = cursor;
                guard.equal = !guard.equal;
                condition = None;
            }
            "S_CBRANCH_SCC0" | "S_CBRANCH_EXECZ"
                if region.is_some_and(|g| !g.bypasses.contains_key(&k)) =>
            {
                if integer_chain && name == "S_CBRANCH_SCC0" {
                    post_exit = post_exit.min(33 + cursor);
                }
                condition = None;
            }
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ"
            | "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ"
                if extended
                    || region.is_some() && !name.contains("EXEC")
                    || matches!(name, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
                        && (images || guard.source == 0 && bypasses.is_empty()) =>
            {
                let target = layout
                    .target(k)
                    .filter(|&end| end > k && (end < program.len() || discard))
                    .ok_or("pixel snapshot branch")?;
                let (loads, writes) = region
                    .and_then(|g| g.bypasses.get(&k).copied())
                    .unwrap_or((true, 0));
                let prior_scc = condition;
                if extended && !name.contains("SCC") {
                    condition = Some(plan.scalar.branch(name, &state, narrow)?);
                } else if matches!(name, "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ") {
                    lod_joins.insert(target);
                    condition = None;
                    if loads {
                        let terms = region
                            .and_then(|g| g.ballots.get(&k))
                            .ok_or("pixel snapshot ballot")?;
                        let predicate = terms
                            .iter()
                            .map(|cmp| {
                                frozen
                                    .get(&cmp.site)
                                    .copied()
                                    .ok_or("pixel snapshot ballot source")
                            })
                            .collect::<Result<Vec<_>, _>>()?;
                        condition = Some(Guard {
                            source: u32::MAX,
                            value: plan.predicates.len() as u32,
                            equal: name == "S_CBRANCH_VCCZ",
                        });
                        plan.predicates.push(predicate);
                    }
                }
                parents.push((guard, inner, guarded_start));
                if loads {
                    let mut test = condition.take().ok_or("pixel snapshot SCC")?;
                    test.equal ^= name == "S_CBRANCH_SCC1";
                    plan.scalar.require(test.source);
                    if images {
                        path.push(test);
                    }
                    guarded_start = cursor;
                    if bypasses.is_empty() {
                        guard = test;
                    } else {
                        inner = test;
                    }
                } else if state
                    .0
                    .iter()
                    .enumerate()
                    .any(|(r, v)| v.site != 0 && writes & (1 << r) != 0)
                {
                    return Err("pixel snapshot bypass overwrites a loaded scalar".into());
                }
                if extended {
                    condition = prior_scc;
                }
                bypasses.push((target, state.0, writes));
            }
            "S_MOV_B32" if dst == 124 => (),
            "S_MOVK_I32" => state.write(dst, 1)?[0] = Source::default(),
            "S_XOR_B64" if images && !narrow && dst == 126 && (a == 126 || b == 126) => {
                condition = None
            }
            "S_MOV_B64" | "S_WQM_B64" if !narrow && dst == 126 => condition = None,
            "S_MOV_B32" | "S_WQM_B32" if (discard || narrow) && dst == 126 => condition = None,
            "S_AND_SAVEEXEC_B32" | "S_AND_SAVEEXEC_B64" if images => {
                if narrow != (name == "S_AND_SAVEEXEC_B32") || !narrow && !dst.is_multiple_of(2) {
                    return Err("pixel snapshot SAVEEXEC width".into());
                }
                state.write(dst, mask_words)?.fill(Source {
                    lane_mask: true,
                    ..Source::default()
                });
                condition = None;
            }
            "S_QUADMASK_B32" | "S_QUADMASK_B64" | "S_WQM_B32" | "S_WQM_B64" if images => {
                if narrow != name.ends_with("_B32") || !narrow && !dst.is_multiple_of(2) {
                    return Err("pixel snapshot quad mask width".into());
                }
                state.write(dst, mask_words)?.fill(Source {
                    lane_mask: true,
                    ..Source::default()
                });
                condition = None;
            }
            "S_ANDN2_B32" | "S_ANDN2_B64" | "S_AND_B32" | "S_AND_B64" | "S_OR_B32" | "S_OR_B64"
                if images
                    && ([a, b, dst].contains(&126)
                        || [a, b]
                            .iter()
                            .any(|&r| state.0.get(r as usize).is_some_and(|s| s.lane_mask))) =>
            {
                if narrow != name.ends_with("_B32") || !narrow && !dst.is_multiple_of(2) {
                    return Err("pixel snapshot live mask width".into());
                }
                if dst != 126 {
                    state.write(dst, mask_words)?.fill(Source {
                        lane_mask: true,
                        ..Source::default()
                    });
                }
                condition = None;
            }
            "S_MOV_B32" | "S_MOV_B64" if images && a == 126 => {
                if narrow != name.ends_with("_B32") || !narrow && !dst.is_multiple_of(2) {
                    return Err("pixel snapshot saved EXEC width".into());
                }
                state.write(dst, mask_words)?.fill(Source {
                    lane_mask: true,
                    ..Source::default()
                });
            }
            "S_MOV_B64" if dst == 106 && region.is_some_and(|g| !g.ballots.is_empty()) => {
                state.write(dst, 2)?.fill(Source::default());
            }
            "S_MOV_B64" | "S_MOV_B32" => {
                let n = if name == "S_MOV_B64" { 2 } else { 1 };
                let mut moved = [Source::default(); 2];
                if a < 108 {
                    for j in 0..n {
                        moved[j as usize] = state.read(a + j)?;
                    }
                }
                if discard && n == 1 && dst < 106 && a >= 128 {
                    moved[0].moved = super::indirect::constant(i, a);
                }
                state.write(dst, n)?.copy_from_slice(&moved[..n as usize]);
            }
            "S_AND_B32" if discard && a == 128 && b == 128 && dst % 4 == 3 => {
                state.write(dst, 1)?[0] = Source {
                    literal: Some(0),
                    ..Source::default()
                };
                condition = None;
            }
            "S_CSELECT_B64" if discard => {
                let pair = |r: u32| -> Result<_, String> {
                    match r {
                        0..=104 if r.is_multiple_of(2) => Ok([state.read(r)?, state.read(r + 1)?]),
                        126 | 128..=208 | 255 => Ok([Source::default(); 2]),
                        _ => Err("pixel snapshot select mask or pair source".into()),
                    }
                };
                let left = pair(a)?;
                let right = pair(b)?;
                let selected = if left == right {
                    left
                } else {
                    [Source::default(); 2]
                };
                state.write(dst, 2)?.copy_from_slice(&selected);
            }
            "S_AND_B64"
                if discard
                    && (a == 128 && b == 128
                        || region.is_some_and(|g| !g.ballots.is_empty()) && dst == 106) =>
            {
                state.write(dst, 2)?.fill(Source::default());
                condition = None;
            }
            "S_AND_B64" if discard_wave64 == Some(true) => {
                for (reg, role) in [(a, "left"), (b, "right")] {
                    if reg > 106 || !reg.is_multiple_of(2) {
                        return Err(format!("pixel snapshot AND {role} mask pair"));
                    }
                    let pair = &state.0[reg as usize..reg as usize + 2];
                    if pair.iter().any(|v| v.pending) {
                        return Err(format!("pixel snapshot AND {role} mask pending load"));
                    }
                    if !pair.iter().all(|v| v.lane_mask) {
                        return Err(format!("pixel snapshot AND {role} not a lane mask"));
                    }
                }
                if dst > 106 || !dst.is_multiple_of(2) {
                    return Err("pixel snapshot AND mask destination".into());
                }
                state.write(dst, 2)?.fill(Source {
                    lane_mask: true,
                    ..Source::default()
                });
                condition = None;
            }
            "S_OR_B32" if discard && b == 128 && dst % 4 == 3 => {
                let literal = if a == 255 && i.words() == 2 {
                    Some(z)
                } else {
                    state.0.get(a as usize).and_then(|v| v.moved)
                };
                let source = if let Some(word) = literal {
                    super::quad_sampler::check_word(word)?;
                    Source {
                        literal: Some(word),
                        ..Source::default()
                    }
                } else {
                    let src = state.read(a)?;
                    if src.site == 0 || src.shift != 0 {
                        return Err("quad sampler descriptor source".into());
                    }
                    src
                };
                state.write(dst, 1)?[0] = source;
                condition = None;
            }
            "S_LSHL_B32" if (128..160).contains(&b) && (!images || state.read(a).is_ok()) => {
                let mut src = state.read(a).map_err(|e| format!("{e} shift"))?;
                if src.shift != 0 {
                    return Err("pixel snapshot composed shift".into());
                }
                src.shift = b - 128;
                state.write(dst, 1)?[0] = src;
                condition = None;
            }
            "S_ADD_I32" | "S_PACK_LL_B32_B16" | "S_AND_B32" | "S_MUL_I32" | "S_MULK_I32"
            | "S_BFM_B32" | "S_BFM_B64" => {
                state
                    .write(dst, if name == "S_BFM_B64" { 2 } else { 1 })?
                    .fill(Source::default());
                condition = None;
            }
            n if n.starts_with("S_LOAD_DWORD") || n.starts_with("S_BUFFER_LOAD_DWORD") => {
                let buffer = n.starts_with("S_BUFFER_");
                let op = if buffer { 0xf4200000 } else { 0xf4000000 };
                let size = w >> 18 & 7;
                let words = 1u32 << size;
                let dest = w >> 6 & 127;
                let base = (w & 63) * 2;
                if discard && cursor + words > MAX_SNAPSHOT_WORDS {
                    return Err("pixel discard snapshot word limit".into());
                }
                if images && cursor + words > MAX_STRUCTURED_WORDS {
                    return Err("structured snapshot word limit".into());
                }
                if (!discard && !images && cursor + words > 128)
                    || size > 4
                    || w & !0x1fff != op | (size << 18)
                    || z & 0x01f00003 != 0
                    || !dest.is_multiple_of(words.min(4))
                    || (buffer && base % 4 != 0)
                {
                    return Err("pixel snapshot load controls".into());
                }
                let root = state
                    .span(base, if buffer { 4 } else { 2 })
                    .map_err(|e| format!("{e} {name} root"))?;
                let array = region
                    .and_then(|g| g.loop_array)
                    .filter(|&(site, _)| site == k);
                let turns = array.map_or(1, |(_, count)| count);
                let byte_offset = z & 0xfffff;
                if (region.is_some_and(|g| g.loop_array.is_some()) && cursor + words * turns > 128)
                    || byte_offset + 4 * (turns - 1) >= 1 << 20
                {
                    return Err("pixel snapshot loop array span".into());
                }
                let offset = if z >> 25 == 125 || array.is_some() {
                    Source::default()
                } else {
                    state
                        .read(z >> 25)
                        .map_err(|e| format!("{e} {name} index"))?
                };
                if !buffer && root >= post_exit {
                    return Err("pixel snapshot integer chain post-exit pointer".into());
                }
                if offset.id >= post_exit {
                    return Err("pixel snapshot integer chain post-exit offset".into());
                }
                plan.scalar.require(offset.id);
                for turn in 0..turns {
                    let (guard, inner) = if path.len() > 2 {
                        let test = Guard {
                            source: u32::MAX,
                            value: plan.path_id(&path) as u32,
                            equal: true,
                        };
                        (test, Guard::default())
                    } else {
                        (guard, inner)
                    };
                    plan.loads.push(Load {
                        frozen: relift_gpu_amdgpu::lower::FrozenLoad {
                            site: k,
                            dst: dest,
                            words,
                            offset: cursor + turn * words,
                            guarded: guard.source != 0,
                        },
                        root,
                        words,
                        byte_offset: byte_offset + 4 * turn,
                        index: offset.id,
                        shift: offset.shift,
                        guard,
                        inner,
                        buffer,
                    });
                }
                for v in state.write(dest, words)? {
                    *v = Source {
                        id: 33 + cursor,
                        site: k + 1,
                        shift: 0,
                        pending: true,
                        lane_mask: false,
                        literal: None,
                        moved: None,
                    };
                    cursor += turns;
                }
            }
            n if matches!(
                n,
                "IMAGE_LOAD"
                    | "IMAGE_SAMPLE"
                    | "IMAGE_SAMPLE_D"
                    | "IMAGE_SAMPLE_C_LZ"
                    | "IMAGE_GET_LOD"
            ) || images
                && (n.starts_with("IMAGE_SAMPLE")
                    || n.starts_with("IMAGE_GATHER4")
                    || matches!(n, "IMAGE_LOAD_MIP" | "IMAGE_GET_RESINFO"))
                || level_zero && n == "IMAGE_SAMPLE_LZ"
                || discard
                    && matches!(n, "IMAGE_SAMPLE_LZ" | "IMAGE_SAMPLE_L" | "IMAGE_SAMPLE_B") =>
            {
                let resource = (z >> 16 & 31) * 4;
                let image = if computed {
                    plan.image(k, &state, resource)?
                } else {
                    state.span(resource, 8).map_err(|e| format!("{e} image"))?
                };
                let base = (z >> 21 & 31) * 4;
                let mut word3 = None;
                let sampler = if level_zero {
                    0
                } else if matches!(name, "IMAGE_LOAD" | "IMAGE_LOAD_MIP" | "IMAGE_GET_RESINFO") {
                    u32::MAX
                } else {
                    let regs = state
                        .0
                        .get(base as usize..base as usize + 4)
                        .ok_or("pixel snapshot sampler source")?;
                    word3 = regs[3].literal;
                    if word3.is_some() {
                        state
                            .span(base, 3)
                            .map_err(|e| format!("{e} sampler prefix"))?
                    } else if computed && regs.iter().any(|s| s.id >= scalar::BASE) {
                        plan.sampler(k, regs)?
                    } else {
                        state
                            .span(base, 4)
                            .map_err(|e| format!("{e} sampler"))?
                            .checked_sub(33)
                            .ok_or("pixel snapshot sampler source")?
                    }
                };
                if image >= post_exit {
                    return Err("pixel snapshot integer chain post-exit image".into());
                }
                let first = if word3.is_some() {
                    post_exit
                } else {
                    post_exit - 33
                };
                if sampler != u32::MAX && sampler >= first {
                    return Err("pixel snapshot integer chain post-exit sampler".into());
                }
                if discard && plan.samples.len() == MAX_SNAPSHOT_IMAGES {
                    return Err("pixel discard snapshot image limit".into());
                }
                if images && guard.source != 0 {
                    if image <= 32
                        || word3.is_some()
                        || i.field("DIM") != Some(1)
                        || path.is_empty()
                    {
                        return Err("pixel snapshot unproved image arm".into());
                    }
                    if plan
                        .samples
                        .iter()
                        .zip(&plan.sample_paths)
                        .any(|(&pair, &id)| id == 0 && pair == [image - 33, sampler])
                    {
                        continue;
                    }
                }
                let guarded = discard && guard.source != 0;
                if guarded {
                    let first = 33 + guarded_start;
                    let nested = bypasses.len() == 2 && inner.source == u32::MAX;
                    if !nested && bypasses.len() != 1 || image < first || i.field("DIM") != Some(1)
                    {
                        return Err("pixel snapshot image needs a matching load guard".into());
                    }
                    let sampler_start = if word3.is_some() {
                        first
                    } else {
                        guarded_start
                    };
                    if sampler < sampler_start {
                        return Err("pixel snapshot sampler needs a matching load guard".into());
                    }
                }
                if images {
                    let id = plan.path_id(&path);
                    plan.sample_paths.push(id);
                }
                plan.guarded_slots.push(guarded);
                if images && plan.samples.len() == MAX_STRUCTURED_SITES {
                    return Err("structured snapshot site limit".into());
                }
                if image <= 32
                    || (!discard && !images && (plan.samples.len() >= 4 || guard.source != 0))
                {
                    return Err("pixel snapshot sample control".into());
                }
                plan.lod_slots
                    .push((discard || images) && name == "IMAGE_GET_LOD");
                if images && word3.is_some() {
                    return Err("pixel snapshot image requires frozen sampler".into());
                }
                plan.clamp_slots.push(
                    images
                        && (name.starts_with("IMAGE_GATHER4")
                            || name.split('_').any(|part| part == "CL")),
                );
                let depth = discard && name == "IMAGE_SAMPLE_C_LZ"
                    || images && name.split('_').any(|part| part == "C");
                plan.depth_slots.push(depth);
                plan.word3.push(word3);
                plan.samples.push([image - 33, sampler]);
                plan.dimensions
                    .push(i.field("DIM").ok_or("pixel snapshot dimension")?);
            }
            n if (discard || images) && n.starts_with("V_CMPX_") => (),
            n if n.starts_with("V_CMP") => {
                let dst = match i.encoding().name {
                    "ENC_VOPC" | "VOPC_INST_LITERAL" => 106,
                    "ENC_VOP3" | "VOP3_INST_LITERAL" => w & 255,
                    "VOPC_VOP_SDWA_SDST_ENC" if i.field("SD") == Some(1) => {
                        i.field("SDST").ok_or("pixel snapshot SDWA destination")?
                    }
                    "VOPC_VOP_SDWA_SDST_ENC" => 106,
                    enc => return Err(format!("pixel snapshot compare encoding {enc}")),
                };
                if !narrow && !dst.is_multiple_of(2) {
                    return Err("pixel snapshot mask alignment".into());
                }
                state.write(dst, mask_words)?.fill(Source {
                    lane_mask: discard_wave64 == Some(true) || images,
                    ..Source::default()
                });
            }
            n if n.starts_with("V_")
                && i.op()
                    .operands
                    .iter()
                    .filter(|o| o.output)
                    .all(|o| matches!(o.kind, relift_gpu_amdgpu::table::Kind::Vgpr)) => {}
            "S_BITCMP0_B32" | "S_BITCMP1_B32" if images => condition = None,
            n if images
                && n.starts_with("S_CMP_")
                && (n.ends_with("_U32") || n.ends_with("_I32")) =>
            {
                condition = None;
            }
            "S_CSELECT_B32" | "S_ADDC_U32" | "S_SUBB_U32" | "S_ADD_U32" | "S_SUB_U32"
            | "S_SUB_I32" | "S_MIN_U32" | "S_MAX_U32" | "S_MIN_I32" | "S_MAX_I32" | "S_OR_B32"
            | "S_XOR_B32" | "S_ANDN2_B32" | "S_ORN2_B32" | "S_NAND_B32" | "S_NOR_B32"
            | "S_XNOR_B32" | "S_LSHL_B32" | "S_LSHR_B32" | "S_ASHR_I32" | "S_BFE_U32"
            | "S_BFE_I32" | "S_ABSDIFF_I32" | "S_LSHL1_ADD_U32" | "S_LSHL2_ADD_U32"
            | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32"
                if images =>
            {
                state.write(dst, 1)?[0] = Source::default();
                condition = None;
            }
            _ => return Err(format!("pixel snapshot {name}")),
        }
    }
    if bypasses.into_iter().any(|(end, incoming, _)| {
        !discard || end != program.len() || incoming.iter().any(|s| s.pending)
    }) || plan.loads.is_empty()
        || state.0.iter().any(|s| s.pending)
    {
        return Err("pixel snapshot incomplete".into());
    }
    debug_assert_eq!(cursor, plan.word_count());
    Ok(plan)
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_gpu_amdgpu::{Decode, Isa};

    #[test]
    fn computed_scalar_guard_and_offset() {
        let mut words = [
            0xbf060504, 0xbf840004, 0x80060405, 0xf4200200, 0x0c000004, 0xbf8cc07f, 0xbf810000,
        ];
        let trace = |w: &[u32]| prove_images(&Isa::Ps5.decode_all(w).unwrap(), 6, true);
        let plan = trace(&words).expect("uniform register compare then computed buffer index");
        let mut c = String::new();
        assert!(
            plan.emit(&mut c, 5)
                .unwrap()
                .contains(".pixel_eval = pixel_eval5")
        );
        assert!(plan.loads[0].guard.equal);
        assert!(plan.loads[0].guard.source >= 0x8000_0000);
        assert!(plan.loads[0].index >= 0x8000_0000);
        words[0] = 0xbf0d0504;
        trace(&words).unwrap();
        words[0] = 0xbf0d0507;
        assert!(trace(&words).is_err());
        words[0] = 0xbf060504;
        words[2] = 0x80060407;
        assert!(trace(&words).is_err());
        words[2] = 0x80000405;
        words[4] = 0xfa000004;
        assert!(trace(&words).is_err());
    }

    #[test]
    fn image_scalar_math_never_licenses_a_resource() {
        let mut words = [
            0xf40c0400, 0xfa000020, 0xbf8cc07f, 0x8f148283, 0xbf0d8114, 0x85148483, 0x88148483,
            0xf4200208, 0xfa000010, 0xbf8cc07f, 0xbf810000,
        ];
        let trace = |w: &[u32]| prove_images(&Isa::Ps5.decode_all(w).unwrap(), 6, true);
        trace(&words).unwrap();
        words[6] = 0x88108483;
        assert!(trace(&words).is_err());
    }

    #[test]
    fn compare_literal_and_movk_clobber_only_their_destinations() {
        let mut words = [
            0xf40c0400, 0xfa000020, 0xbf8cc07f, 0x7d8408ff, 0x1000, 0xb00b0000, 0xf4200208,
            0xfa000010, 0xbf8cc07f, 0xbf810000,
        ];
        let trace = |w: &[u32]| prove(&Isa::Ps5.decode_all(w).unwrap(), 6);
        trace(&words).unwrap();
        words[5] = 0xb0100000;
        assert!(trace(&words).is_err());
    }

    #[test]
    fn image_load_needs_no_sampler_words() {
        let words = [
            0xf40c0400, 0xfa000020, 0xbf8cc07f, 0xf0000f08, 0x00040802, 0xbf8c3f70, 0xbf810000,
        ];
        let plan = prove(&Isa::Ps5.decode_all(&words).unwrap(), 6).unwrap();
        assert_eq!(plan.samples, [[0, u32::MAX]]);
    }

    #[test]
    fn guarded_load_can_terminate_before_the_other_export() {
        let words = [
            0xbf070280, 0xbf840004, 0xf40c0400, 0xfa000020, 0xbf8cc07f, 0xbf810000, 0xbf810000,
        ];
        let plan = prove(&Isa::Ps5.decode_all(&words).unwrap(), 6).unwrap();
        let mut c = String::new();
        plan.emit(&mut c, 1).unwrap();
        assert!(c.contains("{ 1, 8, 32, 0, 0, 3, 0, 0, false }"));
    }

    #[test]
    fn waited_buffer_roots_and_indices_follow_load_versions() {
        let words = [
            0xf40c0400, 0xfa000020, 0xbf8cc07f, 0xf4200208, 0xfa000010, 0xbf8cc07f, 0x8f288508,
            0xf42c0608, 0x50000010, 0xf428080a, 0xfa000010, 0xbf8cc07f, 0xf0800109, 0x01060802,
            0xbf8c3f70, 0xbf810000,
        ];
        let trace = |w: &[u32]| prove(&Isa::Ps5.decode_all(w).unwrap(), 6);
        let plan = trace(&words).unwrap();
        assert_eq!(plan.samples, [[9, 17]]);
        let mut c = String::new();
        plan.emit_samples(&mut c, 7).unwrap();
        assert!(c.contains(".image_sgpr = 9, .dimension = 1, .inline_sampler = { 17u }"));
        assert!(
            plan.emit(&mut c, 7)
                .unwrap()
                .contains(".pixel_load_count = 4")
        );
        assert!(c.contains("{ 33, 8, 16, 41, 5, 0, 0, 0, true }"));
        assert!(c.contains("{ 37, 4, 16, 0, 0, 0, 0, 0, true }"));
        for (at, replacement) in [
            (2, 0xbf800000),
            (5, 0xbf800000),
            (11, 0xbf800000),
            (6, 0x8f288509),
            (13, 0x01070802),
        ] {
            let mut bad = words;
            bad[at] = replacement;
            assert!(trace(&bad).is_err(), "{at}");
        }
    }
}
