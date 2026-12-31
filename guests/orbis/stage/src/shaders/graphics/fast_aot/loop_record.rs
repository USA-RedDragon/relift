//! Detached cyclic reader identity. Never insert these rows into the
//! point or v1 catalog. Do not persist, print or package private programs.

use super::super::graphics_reachable;
use super::geometry::{GeometryRecord, GeometryVariant, check_header};
use super::{Conditional, Contract, Key, Pixel, emit_keyed};
use relift_gpu_amdgpu::cfg::{progress::loaded, vertex_tables::ConstantSource};
use relift_gpu_amdgpu::lower::fast_aot::Obligation;
use relift_gpu_amdgpu::lower::fast_body::{self, LOOP_LIMIT, LOOP_ROOT, SlotKey};
use relift_gpu_amdgpu::lower::fast_graph::LoadedGuard;
use relift_gpu_amdgpu::lower::{Options, fast_wait, normalize_pixel_wait};

pub mod loop_pos1;
pub mod plain;
#[cfg(test)]
mod tests;

/// One static waited buffer dword, not a sample of its value. The pair indexes
/// physical registers, in low/high order, not contiguous entry record slots.
#[derive(Clone, PartialEq, Eq)]
pub struct BoundRead {
    pub node: usize,
    pub pair: [u8; 2],
    pub descriptor: u32,
    pub offset: u32,
    pub destination: u32,
}

/// Distinct checks may share a load but never a turn counter. Each worker
/// freezes the first bound, checks unsigned saturating subtraction of start,
/// the resource ceiling and the actual SCC0 exit before either successor.
#[derive(Clone, PartialEq, Eq)]
pub struct Check {
    pub worker: LoadedGuard,
    pub read: usize,
}

/// Scratch words. Require each active worker fault and the group fault to be
/// zero, each end flag set and the final released status equal to success.
/// Reject the entire private result otherwise, never a truncated prefix.
#[derive(Clone, PartialEq, Eq)]
pub struct FaultPolicy {
    pub root: u32,
    pub limit: u32,
    pub worker_base: u32,
    pub end_base: u32,
    pub group: u32,
    pub status: u32,
    pub success: u32,
}

/// Version 1 of this detached format only. Node indices refer to the dense
/// normalized graph; the full original and both binaries remain authoritative.
/// All immutable span, placement, same-draw PS and synchronization duties stay open.
#[derive(Clone, PartialEq, Eq)]
pub struct LoopRecord {
    pub version: u32,
    pub geometry: GeometryRecord,
    pub slots: SlotKey,
    pub sgprs: u32,
    pub vgprs: u32,
    pub lds_words: u32,
    pub barrier: usize,
    pub allocation: usize,
    pub reads: Box<[BoundRead]>,
    pub guards: Box<[Check]>,
    /// Normalized retirement operations in graph order: node and WAITCNT word.
    pub waits: Box<[(usize, u32)]>,
    pub fault: FaultPolicy,
}

/// Trusted side, created only by rechecking the original and compiling both
/// variants. Equality with a candidate does not select a live worker count.
pub struct LoopPin(LoopRecord);

#[derive(Clone, Copy, PartialEq, Eq)]
enum Profile {
    Param,
    Plain,
    Pos1,
}

fn bindings(c: &Contract<'_>, entry: &[u8]) -> Result<(Vec<BoundRead>, Vec<Check>), &'static str> {
    let guards = c.graph().loop_guards()?;
    let graph = c.graph().graph();
    let (plan, sources) = loaded::snapshot_roots(graph, &[8, 10])?;
    if !plan.partitions().is_empty() || plan.loops().len() != guards.len() {
        return Err("FAST loop guard coverage");
    }
    let mut reads = Vec::new();
    for source in sources {
        let load = source.load;
        let ConstantSource::Buffer(descriptor) = load.source else {
            return Err("FAST loop descriptor");
        };
        if load.words != 1 {
            return Err("FAST loop read width");
        }
        let pair = [source.root, source.root + 1];
        if !pair.iter().all(|r| entry.contains(r)) {
            return Err("FAST loop unsupplied root");
        }
        reads.push(BoundRead {
            node: load.at,
            pair,
            descriptor,
            offset: load.offset,
            destination: graph.nodes[load.at]
                .inst
                .field("SDATA")
                .ok_or("FAST loop destination")?,
        });
    }
    let mut checks = Vec::new();
    for (worker, (&header, region)) in guards.into_iter().zip(plan.loops()) {
        let read = reads
            .iter()
            .position(|r| r.node == region.load)
            .ok_or("FAST loop missing read")?;
        if worker.header != header
            || worker.start != region.start
            || worker.latch + 1 != header + region.body_nodes as usize
            || worker.root != reads[read].pair[0]
            || worker.bound != reads[read].destination
        {
            return Err("FAST loop guard binding");
        }
        checks.push(Check { worker, read });
    }
    Ok((reads, checks))
}

fn waits(c: &Contract<'_>) -> Result<Box<[(usize, u32)]>, String> {
    fast_wait::prove_detailed(c.graph())?;
    let mut waits = Vec::new();
    for (node, site) in c.graph().graph().nodes.iter().enumerate() {
        let mut i = site.inst;
        normalize_pixel_wait(&mut i).map_err(|_| "FAST loop wait encoding")?;
        if i.name() == "S_WAITCNT" {
            waits.push((node, i.raw[0]));
        }
    }
    Ok(waits.into_boxed_slice())
}

fn check_reader(
    key: &Key,
    c: &Contract<'_>,
    pixel: Pixel<'_>,
    variants: &[Conditional<'_>; 2],
) -> Result<u32, String> {
    let exports: Vec<_> = c
        .open()
        .exports
        .iter()
        .map(|e| {
            let i = c.graph().graph().nodes[e.node].inst;
            [i.raw[0], i.raw[1]]
        })
        .collect();
    let params = c.open().exports.iter().filter(|e| e.target >= 32).count();
    let version = if params > 9 { 3 } else { 2 };
    let ctx = &key.context;
    let links = Options::fast_links(
        version,
        [ctx[&0x1c2], ctx[&0x1c3], ctx[&0x207], ctx[&0x1b1]],
        &exports,
        pixel.channels,
        pixel.flat,
        pixel.controls,
        pixel.provoking_last,
    )
    .map_err(|e| e.to_string())?;
    let reader = links.reader();
    for m in variants {
        if m.reader.is_empty() || m.reader != reader {
            return Err("FAST loop reader emission".into());
        }
        if m.link_key != Some(links.key())
            || m.link_extension != links.extension()
            || m.publication_words != links.words()
            || m.scratch_words != links.scratch_words()
        {
            return Err("FAST loop publication layout".into());
        }
    }
    Ok(version)
}

impl LoopPin {
    /// The pixel key is conditional, not proof that this PS consumed the draw.
    /// Only post-exchange factor 128 without guest stores or a POS1 reader.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        pixel: Pixel<'_>,
        ranges: Option<u32>,
    ) -> Result<Self, String> {
        Self::compile_profile(
            header,
            code,
            users,
            math_bank,
            (Profile::Param, Some(pixel)),
            ranges,
        )
    }

    fn compile_profile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        (profile, pixel): (Profile, Option<Pixel<'_>>),
        ranges: Option<u32>,
    ) -> Result<Self, String> {
        let regs = check_header(header, code)?;
        let key = Key::from_tables(header, code, users, math_bank, regs.sh, regs.context)?;
        let c = key.contract().map_err(|error| match profile {
            Profile::Pos1 => loop_pos1::refusal(&key, error),
            _ => error,
        })?;
        let barrier = c.barrier().ok_or("FAST loop exchange")?;
        if !c.graph().cyclic() {
            return Err("FAST loop acyclic".into());
        }
        let actual = match c.open().exports.get(2).map(|e| e.target) {
            None => Profile::Plain,
            Some(13) => Profile::Pos1,
            Some(32) => Profile::Param,
            _ => return Err("FAST loop requires PARAM first".into()),
        };
        match profile {
            Profile::Param if actual != profile => {
                return Err("FAST loop requires PARAM first".into());
            }
            Profile::Param => {}
            Profile::Plain if pixel.is_some() => return Err("FAST plain PARAM key".into()),
            Profile::Plain => plain::check_exports(&c)?,
            Profile::Pos1 if actual != profile => return Err("FAST loop POS1 target".into()),
            Profile::Pos1 => {}
        }
        let (reachable, _) = graphics_reachable(code)?;
        if reachable.is_empty() || !key.original.starts_with(&reachable) {
            return Err("FAST loop reachable identity".into());
        }
        let required = fast_body::requirements(&c)?;
        let entry = required.entry_users(&c, users)?;
        let waits = waits(&c)?;
        let (reads, guards) = bindings(&c, &entry)?;
        let emit = |waves| emit_keyed(&c, waves, users, math_bank, pixel, ranges);
        let variants = [emit(1)?, emit(2)?];
        let [a, b] = &variants;
        for (m, waves) in variants.iter().zip([1, 2]) {
            if m.waves != waves
                || m.compute.is_empty()
                || m.store_capacity.is_some()
                || m.original != key.original
                || m.controls != c.controls()
                || m.users != users
                || m.entry_users != entry
                || m.rows != required.rows
                || m.math_bank != math_bank
                || m.ranges != ranges
                || m.slot_key != SlotKey::default()
            {
                return Err("FAST loop variant key".into());
            }
        }
        if a.compute == b.compute
            || a.entry_layout.version != b.entry_layout.version
            || a.unsupplied_users != b.unsupplied_users
            || a.images != b.images
            || a.image_capacity != b.image_capacity
        {
            return Err("FAST loop inconsistent variants".into());
        }
        let publication_abi = match pixel {
            Some(pixel) => check_reader(&key, &c, pixel, &variants)?,
            None if profile == Profile::Plain => plain::check_reader(&variants)?,
            None => return Err("FAST loop missing reader link".into()),
        };
        let geometry = GeometryRecord {
            version: 1,
            stage: 2,
            wave_size: 64,
            header: header
                .as_chunks::<4>()
                .0
                .iter()
                .copied()
                .map(u32::from_le_bytes)
                .collect(),
            payload: a.original.into(),
            reachable: reachable.into_boxed_slice(),
            sh: key.sh.clone(),
            context: key.context.clone(),
            groups: 1,
            start_valid: 127,
            users: users.into(),
            entry_users: entry.into_boxed_slice(),
            omitted_users: a.unsupplied_users.as_slice().into(),
            rows: required.rows.into_boxed_slice(),
            ranges,
            images: a.images,
            image_capacity: a.image_capacity,
            publication_abi,
            link_key: a.link_key,
            link_extension: a.link_extension,
            scratch_words: a.scratch_words,
            publication_words: a.publication_words,
            math: math_bank.then_some([3, 1, 2]),
            math_required: a.open.math_table_required,
            nan_stop: a.open.runtime_nan_stop_required,
            required: {
                let mut required = a.open.required.to_vec();
                if key.context.contains_key(&0x2ab) {
                    required.push(Obligation::UnknownContextEffect);
                }
                required
            },
            reader: a.reader.as_slice().into(),
            variants: variants.each_ref().map(|m| GeometryVariant {
                waves: m.waves,
                entry: m.entry_layout,
                compute: m.compute.as_slice().into(),
            }),
        };
        Ok(Self(LoopRecord {
            version: 1,
            geometry,
            slots: a.slot_key,
            sgprs: c.limits().sgprs,
            vgprs: c.limits().vgprs,
            lds_words: c.limits().lds_words,
            barrier,
            allocation: c.open().request,
            reads: reads.into_boxed_slice(),
            guards: guards.into_boxed_slice(),
            waits,
            fault: FaultPolicy {
                root: LOOP_ROOT,
                limit: LOOP_LIMIT,
                worker_base: 0,
                end_base: 2,
                group: 10,
                status: 11,
                success: 1,
            },
        }))
    }

    pub fn record(&self) -> &LoopRecord {
        &self.0
    }

    /// Verify one separately supplied candidate, never choosing from duplicates.
    pub fn verify(&self, rows: &[LoopRecord]) -> Result<(), &'static str> {
        let row = match rows {
            [] => return Err("FAST missing loop record"),
            [one] => one,
            _ => return Err("FAST ambiguous loop records"),
        };
        let pin = &self.0;
        if pin.reads.len() != row.reads.len() {
            return Err("FAST loop read");
        }
        for (a, b) in pin.reads.iter().zip(&row.reads) {
            if a.node != b.node {
                return Err("FAST loop read");
            }
            if a.pair != b.pair {
                return Err("FAST loop root");
            }
            if a != b {
                return Err("FAST loop read");
            }
        }
        if pin.guards.len() != row.guards.len() {
            return Err("FAST loop guard");
        }
        for (a, b) in pin.guards.iter().zip(&row.guards) {
            if a.worker.root != b.worker.root {
                return Err("FAST loop root");
            }
            if a.worker.turns != b.worker.turns
                || a.worker.start != b.worker.start
                || a.worker.bound != b.worker.bound
            {
                return Err("FAST loop limit");
            }
            if a != b {
                return Err("FAST loop guard");
            }
        }
        if pin.waits != row.waits {
            return Err("FAST loop wait");
        }
        if pin.fault != row.fault {
            return Err("FAST loop fault");
        }
        let a = &pin.geometry;
        let b = &row.geometry;
        if a.required != b.required {
            return Err("FAST loop obligations");
        }
        if a.variants != b.variants {
            return Err("FAST loop variant");
        }
        if a.reader != b.reader {
            return Err("FAST loop reader");
        }
        if a.publication_abi != b.publication_abi
            || a.link_key != b.link_key
            || a.link_extension != b.link_extension
            || a.publication_words != b.publication_words
            || a.scratch_words != b.scratch_words
        {
            return Err("FAST loop publication");
        }
        if row != pin {
            return Err("FAST loop identity");
        }
        Ok(())
    }
}
