//! Detached, offline conditional GS inventory. No runtime or title build consumes it.
//! Enable `fast-aot-catalog` only for an offline, in-memory audit.
//! Private derived code: never save or print rows, digests or modules.

pub mod geometry;
pub mod loop_record;
mod loop_wire;

use super::super::{OrdinaryLaunch, ordinary_launch};
use super::{table, word};
use relift_gpu_amdgpu::cfg::Graph;
use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls};
use relift_gpu_amdgpu::lower::fast_body::{COMPACT_SLOTS, Conditional, Pixel, emit_keyed};
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};

mod pixel;
pub use pixel::{PixelBinding, PixelKey};
#[cfg(test)]
mod tests;

/// Owned projection of a trusted joined emission for this exact contract.
/// The emitter, not the serializer, verifies the body and linked reader.
pub struct Module {
    pub compute: Vec<u32>,
    pub reader: Vec<u32>,
    pub waves: u32,
    pub users: Vec<u8>,
    pub entry_users: Vec<u8>,
    pub unsupplied_users: Vec<u8>,
    pub rows: Vec<(u8, u64)>,
    pub math_bank: bool,
    pub link_key: Option<[u32; 9]>,
    pub ranges: Option<u32>,
    pub publication_words: u32,
}

/// Exact physical input requirements after the joined lane-readiness proof.
pub struct Requirements {
    pub scalars: Vec<u8>,
    pub rows: Vec<(u8, u64)>,
    pub math_table_required: bool,
}

/// Adapter for the joined compiler. Requirements and both emissions must agree.
pub trait Emitter {
    fn requirements(&self, contract: &Contract<'_>) -> Result<Requirements, String>;
    fn emit(
        &self,
        contract: &Contract<'_>,
        waves: u32,
        users: &[u8],
        math_bank: bool,
    ) -> Result<Module, String>;
}

#[derive(PartialEq, Eq, PartialOrd, Ord)]
struct Key {
    original: Vec<u32>,
    sh: BTreeMap<u32, u32>,
    context: BTreeMap<u32, u32>,
    users: Vec<u8>,
    math_bank: bool,
}

/// One atomic pair per complete launch key. Never merged into graphics entries.
#[derive(Default)]
pub struct Catalog {
    pairs: BTreeMap<(Key, Vec<u8>), [Value; 2]>,
}

fn digest(words: &[u32]) -> String {
    let mut hash = Sha256::new();
    for word in words {
        hash.update(word.to_le_bytes());
    }
    hash.finalize()
        .iter()
        .map(|byte| format!("{byte:02x}"))
        .collect()
}

fn binary(words: &[u32], waves: Option<u32>) -> Result<Value, String> {
    if words.len() <= 5 || words[0] != 0x07230203 || words[3] == 0 || words[4] != 0 {
        return Err("FAST module header".into());
    }
    let mut rest = &words[5..];
    let mut entry = None;
    let mut local = None;
    while let Some(&inst) = rest.first() {
        let n = (inst >> 16) as usize;
        if n == 0 || n > rest.len() {
            return Err("FAST module extent".into());
        }
        let args = &rest[1..n];
        match (inst as u16, args) {
            (15, [model, id, 0x6e69616d, 0, ..]) if entry.is_none() => entry = Some((*model, *id)),
            (15, _) => return Err("FAST module entry".into()),
            (16, [id, 17, x, 1, 1]) if local.is_none() => local = Some((*id, *x)),
            (16, [_, 17, ..]) => return Err("FAST module local size".into()),
            _ => {}
        }
        rest = &rest[n..];
    }
    let (model, id) = entry.ok_or("FAST missing module entry")?;
    let expected_model = if waves.is_some() { 5 } else { 0 };
    if model != expected_model || local != waves.map(|x| (id, x)) {
        return Err("FAST module domain".into());
    }
    Ok(json!({"sha256": digest(words), "words": words}))
}

/// A sealed pair borrowed from one checked contract. Both workers, all live
/// requirements and the original (not normalized) words remain available.
/// No JSON importer, user-supplied emitter or runtime catalog insertion.
pub struct PointPair<'a> {
    pub sh: &'a BTreeMap<u32, u32>,
    pub context: &'a BTreeMap<u32, u32>,
    pub variants: [Conditional<'a>; 2],
}

impl PointPair<'_> {
    pub const VERSION: u32 = 1;
}

/// Present only a complete compiler-produced pair for a single authored key.
/// Entry versions 1 through 4 are independent of the legacy inventory format.
/// The consumer receives no grant, actual wave count, placement or entry values.
pub fn with_point_pair<T>(
    header: &[u8],
    code: &[u8],
    users: &[u8],
    math_bank: bool,
    pixel: Option<Pixel<'_>>,
    ranges: Option<u32>,
    consume: impl FnOnce(&PointPair<'_>) -> T,
) -> Result<T, String> {
    let key = Key::read(header, code, users, math_bank)?;
    if header[92] != 4 || key.sh.len() != 4 || key.context.len() != 6 {
        return Err("FAST point register set".into());
    }
    emit_point_pair(&key, pixel, ranges, consume)
}

fn emit_point_pair<T>(
    key: &Key,
    pixel: Option<Pixel<'_>>,
    ranges: Option<u32>,
    consume: impl FnOnce(&PointPair<'_>) -> T,
) -> Result<T, String> {
    let users = key.users.as_slice();
    let math_bank = key.math_bank;
    let contract = key.contract()?;
    if contract.graph().cyclic() {
        return Err("FAST point loop guard".into());
    }
    let emit = |waves| emit_keyed(&contract, waves, users, math_bank, pixel, ranges);
    let variants = [emit(1)?, emit(2)?];
    let [a, b] = &variants;
    if a.waves != 1
        || b.waves != 2
        || a.original != key.original
        || b.original != key.original
        || a.users != users
        || b.users != users
        || a.entry_users != b.entry_users
        || a.unsupplied_users != b.unsupplied_users
        || a.rows != b.rows
        || a.math_bank != math_bank
        || b.math_bank != math_bank
        || a.ranges != ranges
        || b.ranges != ranges
        || a.images != b.images
        || a.image_capacity != b.image_capacity
        || a.link_key != b.link_key
        || a.link_extension != b.link_extension
        || a.publication_words != b.publication_words
        || a.scratch_words != b.scratch_words
        || a.entry_layout.version != b.entry_layout.version
        || a.reader.is_empty()
        || a.reader != b.reader
        || a.compute.is_empty()
        || b.compute.is_empty()
        || a.compute == b.compute
    {
        return Err("FAST inconsistent point pair".into());
    }
    a.require_image_classes(7)?;
    Ok(consume(&PointPair {
        sh: &key.sh,
        context: &key.context,
        variants,
    }))
}

impl Key {
    fn read(header: &[u8], code: &[u8], users: &[u8], math_bank: bool) -> Result<Self, String> {
        if header.len() < 96 || &header[..8] != b"1234\x18\0\0\0" || header[90] != 2 {
            return Err("FAST geometry header".into());
        }
        if code.is_empty()
            || !code.len().is_multiple_of(4)
            || code.len() != word(&header[68..]) as usize
        {
            return Err("FAST code extent".into());
        }
        let loads = &[(0, header)];
        let sh = table(loads, 0, header, 32, usize::from(header[92])).ok_or("FAST SH table")?;
        let context = table(loads, 0, header, 24, 6).ok_or("FAST context table")?;
        Self::from_tables(header, code, users, math_bank, sh, context)
    }

    fn from_tables(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        sh: BTreeMap<u32, u32>,
        context: BTreeMap<u32, u32>,
    ) -> Result<Self, String> {
        let loads = &[(0, header)];
        if sh.contains_key(&0x48) {
            return Err("FAST vertex program".into());
        }
        if super::Catalog::default()
            .lower(loads, 0, 0, header, code)
            .is_ok()
        {
            return Err("FAST ordinary row wins".into());
        }
        Ok(Self {
            original: code
                .as_chunks::<4>()
                .0
                .iter()
                .copied()
                .map(u32::from_le_bytes)
                .collect(),
            sh,
            context,
            users: users.to_vec(),
            math_bank,
        })
    }

    fn contract(&self) -> Result<Contract<'_>, String> {
        let controls = Controls::from_tables(2, Contract::WAVE, &self.sh, &self.context)?;
        let [r1, r2] = controls.gs_resources();
        ordinary_launch(r1, r2)?;
        let graph = Graph::decode_fragment(OrdinaryLaunch, &self.original)
            .map_err(|error| format!("FAST ordinary graph {error:?}"))?;
        let graph = OrdinaryGraph::compare(&self.original, &graph)?;
        Contract::check(graph, controls)
    }

    fn check(&self) -> Result<Contract<'_>, String> {
        let contract = self.contract()?;
        let controls = contract.controls();
        if contract.graph().cyclic() {
            return Err("FAST v1 loop guard".into());
        }
        if contract.requires_image_views() {
            return Err("FAST v1 image table".into());
        }
        if contract.open().exports.len() != 2 {
            return Err("FAST v1 output links".into());
        }
        if self.users.len() != controls.users() as usize
            || self
                .users
                .iter()
                .enumerate()
                .any(|(i, &r)| r == 3 || r > 105 || self.users[..i].contains(&r))
        {
            return Err("FAST user placement".into());
        }
        Ok(contract)
    }

    fn row(
        &self,
        c: &Contract<'_>,
        required: &Requirements,
        waves: u32,
        module: Module,
    ) -> Result<Value, String> {
        if module.link_key.is_some() || module.publication_words != 901 {
            return Err("FAST v1 output links".into());
        }
        if module.ranges.is_some() {
            return Err("FAST v1 range table".into());
        }
        if module.waves != waves || module.users != self.users || module.math_bank != self.math_bank
        {
            return Err("FAST variant key".into());
        }
        let open = c.open();
        if module.rows != required.rows {
            return Err("FAST entry lanes".into());
        }
        let links: Vec<_> = open
            .exports
            .iter()
            .map(|e| (e.node, e.target, e.mask))
            .collect();
        let needs: Vec<_> = open
            .required
            .iter()
            .map(|need| format!("{need:?}"))
            .collect();
        let limits = c.limits();
        let bank = self
            .math_bank
            .then(|| json!({"set": 1, "binding": 2, "abi": 3}));
        let compute = binary(&module.compute, Some(waves))?;
        let reader = binary(&module.reader, None)?;
        Ok(json!({
            "original": self.original, "sha256": digest(&self.original),
            "stage": 2, "wave_size": 64, "waves": waves, "groups": 1,
            "sh": self.sh, "context": self.context, "users": self.users,
            "entry_users": module.entry_users, "unsupplied_users": module.unsupplied_users,
            "entry_abi": 1, "entry_scalars": required.scalars,
            "math_required": required.math_table_required,
            "runtime_nan_stop_required": open.runtime_nan_stop_required,
            "required": ["index","s3","exec_lo","exec_hi","scc","vcc_lo","vcc_hi",
                "user_values","user_placement"], "vectors": module.rows,
            "sgprs": limits.sgprs, "vgprs": limits.vgprs, "lds_words": limits.lds_words,
            "slots": limits.slots, "barrier": c.barrier(), "allocation": open.request,
            "direct": {"auto_points": 1, "instances": 1, "zero_offsets": true,
                "restart": false, "predicate": false, "streamout": false, "stereo": false},
            "links": links, "publication_abi": 1, "topology": "point-to-triangle-strip",
            "set0": ["immutable_entry", "immutable_guest", "publication", "cleared_scratch"],
            "grant": 7, "guest_address_bits": 48, "scratch_words": 7696, "publication_words": 901,
            "float_mode": Contract::FLOAT_MODE, "ieee": Contract::IEEE,
            "dx10_clamp": Contract::DX10_CLAMP, "math_table": bank,
            "open": needs, "compute": compute, "reader": reader
        }))
    }
}

impl Catalog {
    /// Input is a complete AGC v24 header with relative tables and its exact code extent.
    /// Supply the joined compiler, never an audit emitter. A placement is a conditional
    /// key only; it does not witness physical registers or wave membership at a draw.
    pub fn record(
        &mut self,
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        emitter: &impl Emitter,
    ) -> Result<(), String> {
        let key = Key::read(header, code, users, math_bank)?;
        let contract = key.check()?;
        let required = emitter.requirements(&contract)?;
        if required.math_table_required && !math_bank {
            return Err("FAST math table".into());
        }
        if required.scalars.iter().any(|r| !users.contains(r)) {
            return Err("FAST missing entry scalar".into());
        }
        if required.rows.is_empty()
            || required.rows.iter().any(|row| row.1 == 0)
            || !required.rows.windows(2).all(|w| w[0].0 < w[1].0)
        {
            return Err("FAST required lanes".into());
        }
        let (entry_users, unsupplied): (Vec<_>, Vec<_>) = users
            .iter()
            .copied()
            .partition(|r| users.len() <= COMPACT_SLOTS || required.scalars.contains(r));
        if entry_users.len() > COMPACT_SLOTS {
            return Err("FAST v1 catalog refuses entry v3/v4".into());
        }
        let variant = |waves| {
            let module = emitter.emit(&contract, waves, users, math_bank)?;
            if module.entry_users != entry_users || module.unsupplied_users != unsupplied {
                return Err("FAST entry user key".into());
            }
            key.row(&contract, &required, waves, module)
        };
        let pair = [variant(1)?, variant(2)?];
        if pair[0]["reader"] != pair[1]["reader"] {
            return Err("FAST inconsistent reader".into());
        }
        let key = (key, entry_users);
        if let Some(old) = self.pairs.get(&key)
            && old != &pair
        {
            return Err("FAST conflicting conditional pair".into());
        }
        self.pairs.insert(key, pair);
        Ok(())
    }

    /// In-memory only. Do not log, persist or package the returned private data.
    pub fn bytes(&self) -> Vec<u8> {
        let rows: Vec<_> = self.pairs.values().flatten().collect();
        serde_json::to_vec(&json!({"kind": "FAST-conditional", "version": 1, "entries": rows}))
            .expect("JSON values")
    }

    /// Compare with the trusted emission, not a digest supplied by the input.
    /// Return only aggregate statistics, never program data or identifiers.
    pub fn verified_totals(&self, bytes: &[u8]) -> Result<String, &'static str> {
        if self.bytes() != bytes {
            return Err("FAST noncanonical or mismatched catalog");
        }
        let file: Value = serde_json::from_slice(bytes).map_err(|_| "FAST catalog encoding")?;
        let rows = file["entries"].as_array().ok_or("FAST entries")?;
        let mut counts = BTreeMap::<&str, usize>::new();
        for row in rows {
            let field = "runtime_nan_stop_required";
            let needed = row[field].as_bool().ok_or("FAST arithmetic obligation")?;
            *counts.entry(field).or_default() += usize::from(needed);
            for need in row["open"].as_array().ok_or("FAST open")? {
                *counts
                    .entry(need.as_str().ok_or("FAST condition")?)
                    .or_default() += 1;
            }
        }
        let programs: BTreeSet<_> = self.pairs.keys().map(|(key, _)| &key.original).collect();
        Ok(format!(
            "entries={} distinct_programs={} open={counts:?}",
            rows.len(),
            programs.len()
        ))
    }
}
