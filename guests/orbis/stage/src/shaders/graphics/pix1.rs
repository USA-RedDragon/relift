//! Detached inventory of conditional PIX1 fragments. Never serialize or log rows.
//! This audit neither adds ordinary graphics entries nor authorizes a draw.

use super::super::ordinary_launch;
use super::{Options, Stage, dense_parameters, graphics_reachable, pixel_key, table, word};
use relift_gpu_amdgpu::lower::sampled_exports;
use std::collections::{BTreeMap, BTreeSet, btree_map::Entry};

mod pin;
pub use pin::{verify_pin, with_pin};

#[cfg(test)]
mod tests;

/// Trusted compiler boundary. Verify guest semantics, final graph, instruction
/// readiness, fault reporting and the exact correspondence of sites to code.
pub trait Emitter {
    fn emit(&self, key: &Key, options: &Options) -> Result<Module, String>;
}

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
pub struct Limits {
    pub ranges: u32,
    pub slots: u32,
    pub fuel: u32,
}

/// One link control per declared parameter, in order. No inferred host state.
#[derive(Clone)]
pub struct Request {
    pub layout_version: u32,
    pub limits: Limits,
    pub link: Vec<u32>,
    pub math_bank: bool,
}

#[derive(Clone, Copy, Eq, PartialEq, Ord, PartialOrd)]
pub struct Controls {
    pub users: u32,
    pub declared: u32,
    pub inputs: u32,
    pub colour: u32,
    pub shader_mask: u32,
    pub wave: u32,
    pub mode: u32,
}

/// PIX1 P fixes center, single sample, FP32 RTE and signed zero/Inf/NaN
/// preservation, emulated flush, shaderInt64 and fragmentStoresAndAtomics.
/// Admission additionally needs a compatible link, immutable authorized ranges
/// and views, private fault and color storage, completion and atomic publication.
#[derive(Clone, Eq, PartialEq, Ord, PartialOrd)]
pub struct Key {
    pub stage: u8,
    pub original: Vec<u32>,
    pub sh: BTreeMap<u32, u32>,
    pub context: BTreeMap<u32, u32>,
    pub link: Vec<u32>,
    pub user_mask: u32,
    pub controls: Controls,
    pub math_bank: bool,
    pub layout_version: u32,
    pub limits: Limits,
}

/// Dense issue ordinal and final node. Kinds 1..4: SMEM, buffer, global, image.
#[derive(Clone, Copy, Eq, PartialEq)]
pub struct Site {
    pub id: u32,
    pub kind: u32,
    pub node: u32,
    pub dwords: u32,
}

/// One compatible float 2D class. Load, explicit L and LZ only.
#[derive(Eq, PartialEq)]
pub struct ImageUse {
    pub id: u32,
    pub site: u32,
    pub opcode: u32,
    pub dmask: u32,
    pub image_sgpr: u32,
    pub sampler_sgpr: Option<u32>,
}

/// Optional direct user pair span. Never a grant to read memory.
#[derive(Eq, PartialEq)]
pub struct Hint {
    pub site: u32,
    pub pair: u32,
    pub bytes: u32,
}

#[derive(Eq, PartialEq)]
pub struct Requirements {
    pub shader_mask: u32,
    pub channels: [u32; 4],
    pub barycentric: bool,
    pub sites: Vec<Site>,
    pub uses: Vec<ImageUse>,
    pub hints: Vec<Hint>,
}

pub struct Module {
    pub key: Key,
    pub fragment: Vec<u32>,
    pub requirements: Requirements,
}

#[derive(Default)]
pub struct Catalog {
    rows: BTreeMap<Key, (Vec<u32>, Requirements)>,
    conflict: bool,
}

/// Distinct original programs, not variants. Never add to ordinary totals.
pub struct Totals {
    pub entries: usize,
    pub conditionally_emitted: usize,
    /// Entries per prerequisite, not distinct programs or proven capabilities.
    pub requirements: BTreeMap<&'static str, usize>,
}

impl Key {
    fn parse(header: &[u8], code: &[u8], request: Request) -> Result<(Self, Options), String> {
        if request.layout_version != 1 {
            return Err("PIX1 layout version".into());
        }
        let limits = request.limits;
        if limits.ranges > 64 || limits.slots > 16 || !(1..=65536).contains(&limits.fuel) {
            return Err("PIX1 limits".into());
        }
        if header.len() < 96 || &header[..8] != b"1234\x18\0\0\0" {
            return Err("PIX1 graphics header".into());
        }
        if header[90] != 1 {
            return Err("PIX1 pixel stage".into());
        }
        let (words, tail) = code.as_chunks::<4>();
        if words.is_empty() || !tail.is_empty() || code.len() != word(&header[68..]) as usize {
            return Err("PIX1 code extent".into());
        }
        let loads = &[(0, header)];
        let sh = table(loads, 0, header, 32, usize::from(header[92])).ok_or("PIX1 SH table")?;
        let context = table(loads, 0, header, 24, 6).ok_or("PIX1 context table")?;
        let [Some(&lo), Some(&hi), Some(&mode), Some(&rsrc)] = [8, 9, 10, 11].map(|i| sh.get(&i))
        else {
            return Err("PIX1 missing SH field".into());
        };
        let [
            Some(&ena),
            Some(&inputs),
            Some(&control),
            Some(&bary),
            Some(&depth),
            Some(&colour),
        ] = [0x1b3, 0x1b4, 0x1b6, 0x1b8, 0x1c4, 0x1c5].map(|i| context.get(&i))
        else {
            return Err("PIX1 missing PS field".into());
        };
        ordinary_launch(mode, rsrc).map_err(|_| "PIX1 launch flags")?;
        let users = ((rsrc >> 1) & 31) | ((rsrc >> 22) & 32);
        let declared = control & 63;
        if lo != 0 || hi != 0 || !(2..=32).contains(&users) || mode & 0x8ff000 != 0xc0000 {
            return Err("PIX1 resource launch".into());
        }
        if control & !0x803f != 0 || declared > 31 || request.link.len() != declared as usize {
            return Err("PIX1 parameter link".into());
        }
        if inputs != ena
            || inputs & !0xf00 != 2
            || bary & !(1 << 24) != 0
            || depth != 0
            || !matches!(colour, 1 | 4 | 9)
        {
            return Err("PIX1 center controls".into());
        }
        let (_, program) = graphics_reachable(code).map_err(|_| "PIX1 graphics graph")?;
        let mut mask = None;
        for export in program.iter().filter(|i| i.name() == "EXP") {
            let current =
                sampled_exports(std::slice::from_ref(export), colour).map_err(|_| "PIX1 export")?;
            if current == 0 || mask.replace(current).is_some_and(|old| old != current) {
                return Err("PIX1 inconsistent MRT0".into());
            }
        }
        let (mode, clamp) = pixel_key(mode, 1 << 13);
        let mut options = Options::graphics(Stage::Pixel, users, inputs);
        options.float_mode = 0xc0;
        options.ieee = false;
        options.color_format = colour;
        options.wave64 = control & 0x8000 == 0;
        options.dx10_clamp = clamp;
        let controls = Controls {
            users,
            declared,
            inputs,
            colour,
            shader_mask: mask.ok_or("PIX1 missing MRT0")?,
            wave: if options.wave64 { 64 } else { 32 },
            mode,
        };
        let key = Self {
            stage: header[90],
            original: words.iter().copied().map(u32::from_le_bytes).collect(),
            sh,
            context,
            link: request.link,
            user_mask: u32::MAX >> (32 - users),
            controls,
            math_bank: request.math_bank,
            layout_version: request.layout_version,
            limits,
        };
        Ok((key, options))
    }
}

impl Requirements {
    fn validate(&self, key: &Key) -> Result<(), &'static str> {
        let c = key.controls;
        if self.shader_mask != c.shader_mask
            || self.barycentric != (self.channels != [0; 4])
            || dense_parameters(&self.channels, c.declared).is_none()
            || (c.declared..32).any(|n| self.channels[(n / 8) as usize] >> (4 * (n % 8)) & 15 != 0)
        {
            return Err("PIX1 emitted link");
        }
        let mut images = self.uses.iter().enumerate();
        let mut previous = None;
        let mut reads = false;
        for (index, site) in self.sites.iter().enumerate() {
            if site.id as usize != index + 1
                || site.node >= 4096
                || previous.replace(site.node).is_some_and(|n| n >= site.node)
            {
                return Err("PIX1 site order");
            }
            if !matches!(site.kind, 1..=4) || !(1..=16).contains(&site.dwords) {
                return Err("PIX1 site type");
            }
            if site.kind != 4 {
                reads = true;
                continue;
            }
            let (i, image) = images.next().ok_or("PIX1 missing image use")?;
            if image.id as usize != i + 1
                || image.site != site.id
                || !matches!(
                    (image.opcode, image.sampler_sgpr),
                    (0, None) | (36 | 39, Some(0..=102))
                )
                || image.image_sgpr > 98
                || !image.image_sgpr.is_multiple_of(4)
                || image.sampler_sgpr.is_some_and(|s| {
                    !s.is_multiple_of(4) || (s < image.image_sgpr + 8 && image.image_sgpr < s + 4)
                })
                || image.dmask > 15
                || image.dmask.count_ones() != site.dwords
            {
                return Err("PIX1 image use");
            }
        }
        if images.next().is_some()
            || self.uses.is_empty() != (key.limits.slots == 0)
            || reads != (key.limits.ranges != 0)
        {
            return Err("PIX1 resource limits");
        }
        let mut hints = BTreeSet::new();
        for hint in &self.hints {
            if hint.site == 0
                || hint.site as usize > self.sites.len()
                || hint.pair >= c.users - 1
                || hint.bytes == 0
                || !hint.bytes.is_multiple_of(4)
                || !hints.insert((hint.site, hint.pair))
            {
                return Err("PIX1 supply hint");
            }
        }
        Ok(())
    }
}

/// Check the compiler's fragment envelope rather than treating a compute entry
/// as evidence of a pixel program. This does not replace SPIR-V validation.
fn fragment(words: &[u32], key: &Key, req: &Requirements) -> Result<(), &'static str> {
    let [0x0723_0203, 0x0001_0500, _, bound, 0, instructions @ ..] = words else {
        return Err("PIX1 fragment header");
    };
    let mut body = instructions;
    let mut entry = None;
    let mut interface = BTreeSet::new();
    let mut modes = BTreeSet::new();
    let mut caps = BTreeSet::new();
    let mut sets = BTreeSet::new();
    let mut bindings = BTreeMap::new();
    let mut variables = BTreeMap::new();
    let mut locations = BTreeMap::new();
    let mut memory = false;
    let mut function = false;
    let mut label = false;
    let mut returned = false;
    let mut ended = false;
    let mut pointers = BTreeMap::new();
    let mut reports = BTreeSet::new();
    while let Some(&first) = body.first() {
        let n = (first >> 16) as usize;
        if n == 0 || ended {
            return Err("PIX1 fragment extent");
        }
        let (inst, tail) = body.split_at_checked(n).ok_or("PIX1 fragment extent")?;
        body = tail;
        match (first as u16, &inst[1..]) {
            (17, [cap @ (1 | 11 | 50 | 4466 | 4467 | 5284)]) => {
                caps.insert(*cap);
            }
            (17, _) => return Err("PIX1 capability"),
            (14, [0, 1]) if !memory => memory = true,
            (14, _) => return Err("PIX1 memory model"),
            (15, _) if entry.is_some() => return Err("PIX1 duplicate entry"),
            (15, [4, id, 0x6e69_616d, 0, ids @ ..]) if *id != 0 && id < bound => {
                entry = Some(*id);
                if ids
                    .iter()
                    .any(|i| *i == 0 || i >= bound || !interface.insert(*i))
                {
                    return Err("PIX1 fragment interface");
                }
            }
            (15, _) => return Err("PIX1 fragment entry"),
            (16, [id, mode @ 7] | [id, mode @ (4461 | 4462), 32])
                if Some(*id) == entry && modes.insert(*mode) => {}
            (16 | 331, _) => return Err("PIX1 execution mode"),
            (71, [id, 34, 1]) if sets.insert(*id) => {}
            (71, [id, 33, binding]) if bindings.insert(*binding, *id).is_none() => {}
            (71, [id, 30, location]) if locations.insert(*id, *location).is_none() => {}
            (71, [_, 30 | 33 | 34, ..]) => return Err("PIX1 descriptor decoration"),
            (59, [_, id, storage, ..])
                if !function
                    && interface.contains(id)
                    && variables.insert(*id, *storage).is_none() => {}
            (59, _) if !function => return Err("PIX1 fragment variable"),
            (54, [_, id, _, _]) if !function && entry == Some(*id) => function = true,
            (54, _) => return Err("PIX1 entry function"),
            (248, [_]) if function => label = true,
            (65, [_, id, base, ..]) if label => {
                pointers.insert(*id, *base);
            }
            (241, [_, _, ptr, _, _, _]) if label => {
                reports.insert(*ptr);
            }
            (253, []) if label => returned = true,
            (56, []) if returned => ended = true,
            (56, _) => return Err("PIX1 incomplete fragment"),
            _ => {}
        }
    }
    if !ended
        || variables.len() != interface.len()
        || !memory
        || !caps.contains(&1)
        || !caps.contains(&11)
        || modes != BTreeSet::from([7, 4461, 4462])
        || !caps.contains(&4466)
        || !caps.contains(&4467)
    {
        return Err("PIX1 incomplete fragment");
    }
    if caps.contains(&5284) != req.barycentric {
        return Err("PIX1 barycentric capability");
    }
    let mut expected = BTreeMap::from([(0, 12), (1, 12), (137, 12)]);
    if key.math_bank {
        expected.insert(2, 12);
    }
    if key.limits.slots != 0 {
        expected.insert(7, 12);
        for slot in 0..key.limits.slots {
            expected.insert(3 + slot + u32::from(slot >= 4), 0);
        }
    }
    if variables
        .values()
        .filter(|&&s| matches!(s, 0 | 2 | 12))
        .count()
        != expected.len()
        || bindings.len() != expected.len()
        || sets.len() != expected.len()
        || expected.iter().any(|(binding, storage)| {
            bindings.get(binding).is_none_or(|id| {
                !sets.remove(id) || !interface.contains(id) || variables.get(id) != Some(storage)
            })
        })
    {
        return Err("PIX1 descriptor layout");
    }
    if reports.is_empty()
        || reports
            .iter()
            .any(|ptr| pointers.get(ptr) != bindings.get(&137))
    {
        return Err("PIX1 fault binding");
    }
    let mut outputs = variables.iter().filter(|&(_, &storage)| storage == 3);
    if !matches!(outputs.next(), Some((id,_)) if interface.contains(id) && locations.get(id) == Some(&0))
        || outputs.next().is_some()
    {
        return Err("PIX1 fragment output");
    }
    Ok(())
}

const CONFLICT: &str = "PIX1 conflicting payload";

impl Catalog {
    /// Use only on an ordinary miss. Recheck precedence including any enabled
    /// checked path in a disposable catalog, never the caller's ordinary map.
    pub fn record(
        &mut self,
        header: &[u8],
        code: &[u8],
        request: Request,
        emitter: &impl Emitter,
    ) -> Result<(), String> {
        if self.conflict {
            return Err(CONFLICT.into());
        }
        let (key, options) = Key::parse(header, code, request)?;
        if super::Catalog::default()
            .lower(&[(0, header)], 0, 0, header, code)
            .is_ok()
        {
            return Err("PIX1 ordinary row wins".into());
        }
        let module = emitter.emit(&key, &options)?;
        self.insert(&key, module)
    }

    fn insert(&mut self, key: &Key, module: Module) -> Result<(), String> {
        if module.key != *key {
            return Err("PIX1 emitted key".into());
        }
        let payload = (module.fragment, module.requirements);
        match self.rows.entry(module.key) {
            Entry::Occupied(row) if row.get() == &payload => Err("PIX1 duplicate row".into()),
            Entry::Occupied(_) => {
                self.conflict = true;
                Err(CONFLICT.into())
            }
            Entry::Vacant(row) => {
                payload.1.validate(key)?;
                fragment(&payload.0, key, &payload.1)?;
                row.insert(payload);
                Ok(())
            }
        }
    }

    /// A conflict invalidates the entire count, including earlier insertions.
    pub fn totals(&self) -> Result<Totals, &'static str> {
        if self.conflict {
            return Err(CONFLICT);
        }
        let programs: BTreeSet<_> = self.rows.keys().map(|key| &key.original).collect();
        let mut requirements = BTreeMap::new();
        for (key, (_, req)) in &self.rows {
            for (name, needed) in [
                ("launch and link", true),
                ("shaderInt64", true),
                ("FP32 RTE and signed zero/Inf/NaN preserve", true),
                ("fragmentStoresAndAtomics", true),
                ("private attachment and completion", true),
                ("fragmentShaderBarycentric", req.barycentric),
                ("immutable ranges", key.limits.ranges != 0),
                ("typed image directory", key.limits.slots != 0),
                ("math table", key.math_bank),
            ] {
                if needed {
                    *requirements.entry(name).or_default() += 1;
                }
            }
        }
        Ok(Totals {
            requirements,
            entries: self.rows.len(),
            conditionally_emitted: programs.len(),
        })
    }
}
