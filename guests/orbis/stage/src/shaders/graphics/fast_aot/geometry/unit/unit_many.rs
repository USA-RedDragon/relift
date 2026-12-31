//! Detached conditional links, not evidence of an actual pixel shader or draw.

use super::super::check_unit_header;
use super::{
    Conditional, Contract, Controls, GeometryRecord, Graph, Key, Obligation, OrdinaryLaunch, Pixel,
    SlotKey, UNIT, UnitPin, emit_unit_keyed, graphics_reachable, ordinary_launch,
};
use relift_gpu_amdgpu::lower::{Options, fast_body};
use std::collections::BTreeMap;

/// Owned effective input layout. Packing is deliberately outside Pixel:
/// an unpacked reader must not be selected by dropping that distinction.
#[derive(Clone, PartialEq, Eq)]
pub struct LinkRecord {
    pub channels: [u32; 4],
    pub flat: u32,
    pub controls: Box<[u32]>,
    pub provoking_last: bool,
    pub packed: bool,
}

impl LinkRecord {
    /// Borrow the lowerer's fields. Always compare packing separately.
    pub fn pixel(&self) -> Pixel<'_> {
        Pixel {
            channels: self.channels,
            flat: self.flat,
            controls: &self.controls,
            provoking_last: self.provoking_last,
        }
    }

    /// Check only the link portion of both joined emissions. A store profile
    /// must check its own per-worker scratch and publication tails separately.
    pub fn check(
        contract: &Contract<'_>,
        pixel: Pixel<'_>,
        packed: bool,
        variants: &[Conditional<'_>; 2],
        context: &BTreeMap<u32, u32>,
    ) -> Result<Self, String> {
        if packed {
            return Err("FAST many packing".into());
        }
        if !contract.controls().single_phase() {
            return Err("FAST many unit domain".into());
        }
        let sites = &contract.open().exports;
        let count = sites.iter().filter(|e| e.target >= 32).count();
        if count == 0 {
            return Err("FAST many missing PARAM output".into());
        }
        let exports = sites
            .iter()
            .map(|e| {
                let i = contract.graph().graph().nodes[e.node].inst;
                [i.raw[0], i.raw[1]]
            })
            .collect::<Vec<_>>();
        let reg = |n| {
            context
                .get(&n)
                .copied()
                .ok_or("FAST many missing geometry control")
        };
        let links = Options::fast_links(
            if count > 9 { 3 } else { 2 },
            [reg(0x1c2)?, reg(0x1c3)?, reg(0x207)?, reg(0x1b1)?],
            &exports,
            pixel.channels,
            pixel.flat,
            pixel.controls,
            pixel.provoking_last,
        )
        .map_err(|e| e.to_string())?;
        let reader = links.reader();
        for (m, waves) in variants.iter().zip([1, 2]) {
            if m.waves != waves
                || m.controls != contract.controls()
                || m.reader.is_empty()
                || m.reader != reader
            {
                return Err("FAST many reader".into());
            }
            if m.link_key != Some(links.key()) || m.link_extension != links.extension() {
                return Err("FAST many publication key".into());
            }
            if m.store_capacity.is_none()
                && (m.publication_words != links.words()
                    || m.scratch_words != links.scratch_words())
            {
                return Err("FAST many publication size".into());
            }
        }
        Ok(Self {
            channels: pixel.channels,
            flat: pixel.flat,
            controls: pixel.controls.into(),
            provoking_last: pixel.provoking_last,
            packed,
        })
    }

    /// Equality against a checked pin, not standalone validation.
    pub fn verify(&self, pixel: Pixel<'_>, packed: bool) -> Result<(), &'static str> {
        if self.channels != pixel.channels {
            return Err("FAST many channels");
        }
        if self.flat != pixel.flat {
            return Err("FAST many flat");
        }
        if &*self.controls != pixel.controls {
            return Err("FAST many controls");
        }
        if self.provoking_last != pixel.provoking_last {
            return Err("FAST many provoking vertex");
        }
        if self.packed != packed {
            return Err("FAST many packing");
        }
        Ok(())
    }
}

/// Keep this separate from UnitRecord and the single-flat authored adapter.
/// The clip mask is conditional on the POS1 interpretation and still requires
/// the clip-distance feature, distance limits and component limits at use.
#[derive(Clone, PartialEq, Eq)]
pub struct ManyRecord {
    pub geometry: GeometryRecord,
    pub slots: SlotKey,
    pub link: LinkRecord,
    pub clip_mask: u32,
}

/// Unlinked, POS0-only identity. Neither the absence of PARAMs nor the
/// projection proves that a particular pixel shader can consume this draw.
#[derive(Clone, PartialEq, Eq)]
pub struct PlainRecord {
    pub geometry: GeometryRecord,
    pub slots: SlotKey,
}

pub struct PlainPin(PlainRecord);

impl PlainPin {
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
        math_bank: bool,
    ) -> Result<Self, String> {
        let (geometry, link) = project(header, code, users, slots, math_bank, None)?;
        if link.is_some() {
            return Err("FAST plain link".into());
        }
        Ok(Self(PlainRecord { geometry, slots }))
    }

    pub fn record(&self) -> &PlainRecord {
        &self.0
    }

    pub fn verify(&self, rows: &[PlainRecord]) -> Result<(), &'static str> {
        match rows {
            [] => Err("FAST missing plain record"),
            [row] if row == &self.0 => Ok(()),
            [_] => Err("FAST plain identity"),
            _ => Err("FAST ambiguous plain records"),
        }
    }
}

pub(super) fn matching_pair(contract: &Contract<'_>, [a, b]: &[Conditional<'_>; 2]) -> bool {
    a.compute != b.compute
        && a.entry_layout.version == b.entry_layout.version
        && a.unsupplied_users == b.unsupplied_users
        && a.images == b.images
        && a.image_capacity == b.image_capacity
        && (a.images != 0) == contract.requires_image_views()
        && a.image_capacity == if a.images == 0 { 0 } else { 4 }
}

fn project(
    header: &[u8],
    code: &[u8],
    users: &[u8],
    slots: SlotKey,
    math_bank: bool,
    layout: Option<(Pixel<'_>, bool)>,
) -> Result<(GeometryRecord, Option<LinkRecord>), String> {
    let regs = check_unit_header(header, code)?;
    let key = Key::from_tables(header, code, users, math_bank, regs.sh, regs.context)?;
    let controls = Controls::unit_from_tables(2, Contract::WAVE, &key.sh, &key.context)?;
    let [r1, r2] = controls.gs_resources();
    ordinary_launch(r1, r2)?;
    let (reachable, _) = graphics_reachable(code)?;
    if reachable.is_empty() || !key.original.starts_with(&reachable) {
        return Err("FAST many reachable identity".into());
    }
    let graph = Graph::decode_fragment(OrdinaryLaunch, &key.original)
        .map_err(|e| format!("FAST ordinary graph {e:?}"))?;
    let c = Contract::check_unit(&key.original, &graph, controls)?;
    if c.graph().cyclic() {
        return Err("FAST many cyclic".into());
    }
    let required = fast_body::requirements(&c)?;
    let entry = required.entry_users(&c, users)?;
    if layout.is_none() && c.open().exports.len() != 2 {
        return Err("FAST plain exports".into());
    }
    let emit = |waves| {
        emit_unit_keyed(
            &c,
            waves,
            users,
            math_bank,
            layout.map(|(pixel, _)| pixel),
            None,
            slots,
        )
    };
    let variants = [emit(1)?, emit(2)?];
    let link = if let Some((pixel, packed)) = layout {
        Some(LinkRecord::check(
            &c,
            pixel,
            packed,
            &variants,
            &key.context,
        )?)
    } else {
        let reader = Options::fast_commit_reader(1, false, 0).map_err(|e| e.to_string())?;
        for (m, waves) in variants.iter().zip([1, 2]) {
            if m.waves != waves
                || m.controls != controls
                || m.reader.is_empty()
                || m.reader != reader
                || m.link_key.is_some()
                || m.link_extension.is_some()
                || m.publication_words != 901
                || m.scratch_words != 7696
            {
                return Err("FAST plain publication".into());
            }
        }
        None
    };
    for m in &variants {
        if m.open.required != UNIT
            || m.slot_key != slots
            || m.original != key.original
            || m.users != users
            || m.entry_users != entry
            || m.rows != required.rows
            || m.math_bank != math_bank
            || m.store_capacity.is_some()
            || m.ranges.is_some()
            || m.compute.is_empty()
        {
            return Err("FAST many variant key".into());
        }
    }
    if !matching_pair(&c, &variants) {
        return Err("FAST many inconsistent variants".into());
    }
    let mut geometry = UnitPin::project(header, &key, reachable, &variants);
    if key.context.contains_key(&0x2ab) {
        geometry.required.push(Obligation::UnknownContextEffect);
    }
    Ok((geometry, link))
}

pub struct ManyPin(ManyRecord);

impl ManyPin {
    /// Acyclic factor-one programs only. Never grant resource access from a
    /// matching header, math bank, image class or hypothetical input layout.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        slots: SlotKey,
        math_bank: bool,
        pixel: Pixel<'_>,
        packed: bool,
    ) -> Result<Self, String> {
        let (geometry, link) =
            project(header, code, users, slots, math_bank, Some((pixel, packed)))?;
        let link = link.ok_or("FAST many missing link")?;
        let clip_mask = geometry.link_key.ok_or("FAST many missing link")?[1];
        Ok(Self(ManyRecord {
            geometry,
            slots,
            link,
            clip_mask,
        }))
    }

    pub fn record(&self) -> &ManyRecord {
        &self.0
    }

    /// Match both original modules and an independently observed layout.
    /// This does not establish the identity or provenance of a pixel shader.
    pub fn verify(
        &self,
        rows: &[ManyRecord],
        pixel: Pixel<'_>,
        packed: bool,
    ) -> Result<(), &'static str> {
        let row = match rows {
            [] => return Err("FAST missing many record"),
            [row] => row,
            _ => return Err("FAST ambiguous many records"),
        };
        self.0.link.verify(pixel, packed)?;
        self.0.link.verify(row.link.pixel(), row.link.packed)?;
        if row != &self.0 {
            return Err("FAST many identity");
        }
        Ok(())
    }
}
