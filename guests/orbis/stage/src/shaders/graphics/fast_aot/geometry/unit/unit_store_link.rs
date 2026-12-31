//! Conditional unit geometry with a private log. No mixed runtime adapter.

use super::super::check_unit_header;
use super::unit_many::LinkRecord;
use super::{
    Conditional, Contract, Controls, GeometryRecord, Graph, Key, Obligation, OrdinaryLaunch, Pixel,
    SlotKey, UNIT, UnitPin, emit_unit_keyed, graphics_reachable, ordinary_launch,
};
use relift_gpu_amdgpu::lower::fast_body;

/// One plain indexed BUFFER_STORE_DWORDX3 under EXEC and entry v5 == 0.
/// Site::prove checks table X4, user index and XYZ, and zero offsets.
/// At most one issue per lane. The counted prefix is not guest write order.
#[derive(Clone, PartialEq, Eq)]
pub struct StoreLinkRecord {
    /// The shared projection's scratch extent is for one worker only.
    pub geometry: GeometryRecord,
    pub slots: SlotKey,
    pub link: LinkRecord,
    /// Binding 2 word offset of the count, followed by the private log.
    pub log_start: u32,
    /// Exact binding 3 lengths for one and two workers respectively.
    pub scratch_words: [u32; 2],
}

impl StoreLinkRecord {
    pub const CAPACITY: u32 = 128;
    pub const ISSUE_WORDS: u32 = 11;
    pub const SCRATCH_PER_LANE: u32 = 9;
}

/// A source-derived identity, not permission to read, issue or publish.
/// StoreReadDisjointness and StoreOrderAndCommit always remain open.
pub struct StoreLinkPin(StoreLinkRecord);

fn layout(variants: &[Conditional<'_>; 2]) -> Result<(u32, [u32; 2]), &'static str> {
    let [abi, clip, count, ..] = variants[0].link_key.ok_or("FAST linked log key")?;
    if clip != 0 || !(2..=32).contains(&count) {
        return Err("FAST linked log PARAM profile");
    }
    let header = match (abi, count) {
        (2, 2..=9) => 910,
        (3, 10..=32) => 914,
        _ => return Err("FAST linked log ABI"),
    };
    let log_start = header + 512 * count;
    let publication = log_start + 1 + StoreLinkRecord::CAPACITY * StoreLinkRecord::ISSUE_WORDS;
    let planes = 16 + 640 * (3 + count.max(9));
    let scratch = [1, 2].map(|waves| planes + waves * 64 * StoreLinkRecord::SCRATCH_PER_LANE);
    for (m, words) in variants.iter().zip(scratch) {
        if m.store_capacity != Some(StoreLinkRecord::CAPACITY)
            || m.publication_words != publication
            || m.scratch_words != words
        {
            return Err("FAST linked log extent");
        }
    }
    Ok((log_start, scratch))
}

impl StoreLinkPin {
    /// Compile both widths for one proposed unpacked interface. This does not
    /// identify an actual pixel shader, its resources or the draw participants.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
        math_bank: bool,
        pixel: Pixel<'_>,
        packed: bool,
    ) -> Result<Self, String> {
        let regs = check_unit_header(header, code)?;
        let key = Key::from_tables(header, code, users, math_bank, regs.sh, regs.context)?;
        let controls = Controls::unit_from_tables(2, Contract::WAVE, &key.sh, &key.context)?;
        let [r1, r2] = controls.gs_resources();
        ordinary_launch(r1, r2)?;
        let graph = Graph::decode_fragment(OrdinaryLaunch, &key.original)
            .map_err(|e| format!("FAST ordinary graph {e:?}"))?;
        for (k, node) in graph.nodes.iter().enumerate() {
            if node.flow.successors().any(|to| to <= k) {
                return Err("FAST linked log cyclic".into());
            }
        }
        if graph
            .nodes
            .iter()
            .any(|n| n.inst.encoding().name.contains("MIMG"))
        {
            return Err("FAST linked log images".into());
        }
        let (reachable, _) = graphics_reachable(code)?;
        if reachable.is_empty() || !key.original.starts_with(&reachable) {
            return Err("FAST linked log reachable identity".into());
        }
        let c = Contract::check_unit_store_log(
            &key.original,
            &graph,
            controls,
            StoreLinkRecord::CAPACITY,
        )?;
        if c.requires_image_views() || c.graph().cyclic() {
            return Err("FAST linked log graph".into());
        }
        let duties = c.open().required.strip_prefix(UNIT);
        if duties
            != Some(
                &[
                    Obligation::StoreReadDisjointness,
                    Obligation::StoreOrderAndCommit,
                ][..],
            )
        {
            return Err("FAST linked log obligations".into());
        }
        let required = fast_body::requirements(&c)?;
        let entry = required.entry_users(&c, users)?;
        let emit = |waves| emit_unit_keyed(&c, waves, users, math_bank, Some(pixel), None, slots);
        let variants = [emit(1)?, emit(2)?];
        let link = LinkRecord::check(&c, pixel, packed, &variants, &key.context)?;
        let (log_start, scratch_words) = layout(&variants)?;
        for m in &variants {
            if m.open.required != c.open().required
                || m.original != key.original
                || m.slot_key != slots
                || m.users != users
                || m.entry_users != entry
                || m.rows != required.rows
                || m.math_bank != math_bank
                || m.ranges.is_some()
                || m.images != 0
                || m.image_capacity != 0
                || m.compute.is_empty()
            {
                return Err("FAST linked log module".into());
            }
        }
        let [a, b] = &variants;
        if a.compute == b.compute
            || a.entry_layout.version != b.entry_layout.version
            || a.unsupplied_users != b.unsupplied_users
        {
            return Err("FAST linked log pair".into());
        }
        let mut geometry = UnitPin::project(header, &key, reachable, &variants);
        if key.context.contains_key(&0x2ab) {
            geometry.required.push(Obligation::UnknownContextEffect);
        }
        Ok(Self(StoreLinkRecord {
            geometry,
            slots,
            link,
            log_start,
            scratch_words,
        }))
    }

    pub fn record(&self) -> &StoreLinkRecord {
        &self.0
    }

    /// Only the compute storage descriptor and reader component budgets.
    /// Range, feature, synchronization and other device checks remain open.
    pub fn check_device(
        &self,
        per_stage: u32,
        per_set: u32,
        vertex: u32,
        fragment: u32,
    ) -> Result<(), &'static str> {
        let buffers = 4 + u32::from(self.0.geometry.math.is_some());
        if per_stage < buffers {
            return Err("FAST maxPerStageDescriptorStorageBuffers");
        }
        if per_set < buffers {
            return Err("FAST maxDescriptorSetStorageBuffers");
        }
        let components = 4 * self.0.link.controls.len() as u32;
        if vertex < 4 + components {
            return Err("FAST maxVertexOutputComponents");
        }
        if fragment < components {
            return Err("FAST maxFragmentInputComponents");
        }
        Ok(())
    }

    /// Compare the complete independent offer and effective layout. Neither
    /// comparison resolves overlapping reads or the ordering of repeated writes.
    pub fn verify(
        &self,
        rows: &[StoreLinkRecord],
        pixel: Pixel<'_>,
        packed: bool,
    ) -> Result<(), &'static str> {
        let row = match rows {
            [] => return Err("FAST missing linked log"),
            [row] => row,
            _ => return Err("FAST ambiguous linked logs"),
        };
        self.0.link.verify(pixel, packed)?;
        self.0.link.verify(row.link.pixel(), row.link.packed)?;
        if row != &self.0 {
            return Err("FAST linked log identity");
        }
        Ok(())
    }
}
