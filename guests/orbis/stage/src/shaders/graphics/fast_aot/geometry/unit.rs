//! Detached single-group identity, never a launch or a memory grant.

use super::super::{
    Contract, Controls, Graph, Key, OrdinaryGraph, OrdinaryLaunch, ordinary_launch,
};
use super::{GeometryRecord, GeometryVariant, Obligation, check_header, graphics_reachable};
use relift_gpu_amdgpu::lower::fast_body::{Conditional, Pixel, SlotKey, emit_unit_keyed};

pub mod unit_many;
pub mod unit_store_link;
pub mod unitparam;

/// Adapter 1, contract 2 denotes exactly this ordered obligation list.
pub const UNIT_GROUP_DRAW: u32 = 2;
const UNIT: &[Obligation] = {
    use Obligation::*;
    &[
        UnitGroupDraw,
        MatchingProgramAndControls,
        NoSystemDebugger,
        WaveMembership,
        EntryValues,
        UserPlacement,
        LaneReadiness,
        CounterRetirement,
        FloatSemantics,
        ImmutableReadAuthority,
        DescriptorPolicy,
        LdsOwnershipAndVisibility,
        OneReachedAllocation,
        AllocationVisibility,
        PhysicalSlots,
        LinkedOutputs,
        CapacityAndDisjointBindings,
        FaultFreeCommit,
    ]
};

/// The two keys follow the one- and two-worker modules in record order.
/// Neither module is evidence that its workers exist at a particular draw.
#[derive(Clone, PartialEq, Eq)]
pub struct UnitRecord {
    pub contract: u32,
    pub slots: [SlotKey; 2],
    pub geometry: GeometryRecord,
}

/// Constructed only from the original source and the joined compiler.
pub struct UnitPin(UnitRecord);

fn limits(key: SlotKey) -> Result<(), &'static str> {
    if key.declared[0] != 3 {
        return Err("FAST unit declared vertices");
    }
    if key.declared[1] != 1 {
        return Err("FAST unit declared primitives");
    }
    if key.reserved[0] != 3 {
        return Err("FAST unit reserved vertices");
    }
    if key.reserved[1] != 1 {
        return Err("FAST unit reserved primitives");
    }
    Ok(())
}

enum Profile<'a> {
    Position,
    Linked(Pixel<'a>),
    Store,
}

impl UnitPin {
    /// Only the authored four-SH, six-CX launch profile. No optional tables,
    /// pixel link, math bank or legacy point-inventory representation.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
    ) -> Result<Self, String> {
        Self::emit(header, code, users, slots, None)
    }

    fn emit(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
        pixel: Option<Pixel<'_>>,
    ) -> Result<Self, String> {
        let profile = pixel.map_or(Profile::Position, Profile::Linked);
        Self::build(header, code, users, slots, profile).map(Self)
    }

    /// Adapter 3 is a detached fixture, not an ordinary UnitPin. Its candidate
    /// sizes describe variant zero only. Check the second module but never
    /// dispatch it: its scratch contains an extra 64 private issue slots.
    pub fn store_fixture(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
    ) -> Result<UnitRecord, String> {
        Self::build(header, code, users, slots, Profile::Store)
    }

    fn build(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
        profile: Profile<'_>,
    ) -> Result<UnitRecord, String> {
        let (pixel, store) = match profile {
            Profile::Position => (None, false),
            Profile::Linked(ps) => (Some(ps), false),
            Profile::Store => (None, true),
        };
        let regs = check_header(header, code)?;
        let key = Key::from_tables(header, code, users, false, regs.sh, regs.context)?;
        let controls = Controls::unit_from_tables(2, Contract::WAVE, &key.sh, &key.context)?;
        let [r1, r2] = controls.gs_resources();
        ordinary_launch(r1, r2)?;
        if header[91..93] != [6, 4]
            || [r1, r2] != [0x002c0007, 18]
            || (pixel.is_none() && key.context[&0x1b1] != 128)
            || key.context[&0x1c3] != 4
            || key.context[&0x207] != 0
        {
            return Err("FAST unit register profile".into());
        }
        limits(slots)?;
        let (reachable, _) = graphics_reachable(code)?;
        if reachable.is_empty() || !key.original.starts_with(&reachable) {
            return Err("FAST unit reachable identity".into());
        }
        let graph = Graph::decode_fragment(OrdinaryLaunch, &key.original)
            .map_err(|error| format!("FAST ordinary graph {error:?}"))?;
        let graph = OrdinaryGraph::compare(&key.original, &graph)?;
        let contract = if store {
            Contract::check_store_log(graph, controls, 1)?
        } else {
            Contract::check(graph, controls)?
        };
        if contract.graph().cyclic()
            || contract.requires_image_views()
            || (pixel.is_none() && contract.open().exports.len() != 2)
        {
            return Err("FAST unit POS0 profile".into());
        }
        let expected = pixel
            .map(|ps| unitparam::link_key(&contract, ps))
            .transpose()?;
        let emit = |waves| emit_unit_keyed(&contract, waves, users, false, pixel, None, slots);
        let variants = [emit(1)?, emit(2)?];
        let [a, b] = &variants;
        for (m, waves) in variants.iter().zip([1, 2]) {
            let extra = [
                Obligation::StoreReadDisjointness,
                Obligation::StoreOrderAndCommit,
            ];
            let suffix = if store { extra.as_slice() } else { &[] };
            if m.open.required.strip_prefix(UNIT) != Some(suffix) {
                return Err("FAST unit obligations".into());
            }
            if m.waves != waves
                || m.store_capacity != store.then_some(1)
                || (store
                    && (m.scratch_words != 7696 + 64 * waves * 9 || m.publication_words != 913))
                || m.slot_key != slots
                || m.controls != controls
                || m.original != key.original
                || m.users != users
                || m.math_bank
                || m.open.math_table_required
                || m.ranges.is_some()
                || m.images != 0
                || m.image_capacity != 0
                || m.link_key != expected
                || m.link_extension.is_some()
                || m.compute.is_empty()
            {
                return Err("FAST unit module key".into());
            }
        }
        if a.entry_users != b.entry_users
            || a.unsupplied_users != b.unsupplied_users
            || a.rows.is_empty()
            || a.rows != b.rows
            || a.open.runtime_nan_stop_required != b.open.runtime_nan_stop_required
            || a.publication_words != b.publication_words
            || (!store && a.scratch_words != b.scratch_words)
            || a.entry_layout.version != b.entry_layout.version
            || a.reader.is_empty()
            || a.reader != b.reader
            || a.compute == b.compute
        {
            return Err("FAST inconsistent unit pair".into());
        }
        let geometry = Self::project(header, &key, reachable, &variants);
        Ok(UnitRecord {
            contract: UNIT_GROUP_DRAW,
            slots: variants.each_ref().map(|m| m.slot_key),
            geometry,
        })
    }

    fn project(
        header: &[u8],
        key: &Key,
        reachable: Vec<u32>,
        variants: &[Conditional<'_>; 2],
    ) -> GeometryRecord {
        let a = &variants[0];
        GeometryRecord {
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
            users: a.users.as_slice().into(),
            entry_users: a.entry_users.as_slice().into(),
            omitted_users: a.unsupplied_users.as_slice().into(),
            rows: a.rows.as_slice().into(),
            ranges: a.ranges,
            images: a.images,
            image_capacity: a.image_capacity,
            publication_abi: a.link_key.map_or(1, |k| k[0]),
            link_key: a.link_key,
            link_extension: a.link_extension,
            scratch_words: a.scratch_words,
            publication_words: a.publication_words,
            math: a.math_bank.then_some([3, 1, 2]),
            math_required: a.open.math_table_required,
            nan_stop: a.open.runtime_nan_stop_required,
            required: a.open.required.to_vec(),
            reader: a.reader.as_slice().into(),
            variants: variants.each_ref().map(|m| GeometryVariant {
                waves: m.waves,
                entry: m.entry_layout,
                compute: m.compute.as_slice().into(),
            }),
        }
    }

    pub fn record(&self) -> &UnitRecord {
        &self.0
    }

    /// Compare one independent record. Never select by prefix or hash.
    pub fn verify(&self, records: &[UnitRecord]) -> Result<(), &'static str> {
        let row = match records {
            [] => return Err("FAST missing unit record"),
            [row] => row,
            _ => return Err("FAST ambiguous unit records"),
        };
        if row.contract != UNIT_GROUP_DRAW {
            return Err("FAST unit contract");
        }
        for key in row.slots {
            limits(key)?;
        }
        let a = &self.0.geometry;
        let b = &row.geometry;
        if b.required != UNIT {
            return Err("FAST unit obligations");
        }
        if a.groups != b.groups || a.start_valid != b.start_valid {
            return Err("FAST unit start");
        }
        if a.users != b.users {
            return Err("FAST unit users");
        }
        if a.entry_users != b.entry_users {
            return Err("FAST unit entry users");
        }
        if a.omitted_users != b.omitted_users {
            return Err("FAST unit omitted users");
        }
        if a.rows != b.rows {
            return Err("FAST unit rows");
        }
        if a.header != b.header || a.payload != b.payload || a.reachable != b.reachable {
            return Err("FAST unit original");
        }
        if a.variants != b.variants {
            return Err("FAST unit variant");
        }
        if a.reader != b.reader {
            return Err("FAST unit reader");
        }
        if row != &self.0 {
            return Err("FAST unit metadata");
        }
        Ok(())
    }
}
