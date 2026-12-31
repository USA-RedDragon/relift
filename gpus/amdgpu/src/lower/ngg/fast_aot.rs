//! Conditional FAST Wave64 obligations. No executable or dispatch authority.

use super::fast_narrow::{self, ProofSet};
use crate::cfg::{Flow, Layout, WaveSize};
use crate::lower::Register::{Scalar, Vector};
use crate::lower::fast_graph::OrdinaryGraph;
use crate::lower::tx::{fast_global, fast_store::Site};
use crate::lower::{
    Options, Register, RegisterAccess, Stage, tx::access::conditional,
    valu::wave_math::table_requirement,
};
use crate::{Decode, Inst, Isa};
use std::collections::{BTreeMap, BTreeSet};

pub mod groupfree;

const MAX_WORDS: usize = 65536;
/// RDNA 2 ISA §11: EXP targets 32 through 63 are PARAM0 through PARAM31.
pub(in crate::lower) const MAX_PARAMS: usize = 32;
/// RDNA 2 ISA §3.12.2, Geometry Shader (ES+GS), not a placement rule.
pub(crate) const MAX_USERS: u32 = 32;

/// Dense, static may-accesses. Slot and GLOBAL operations are modeled here;
/// this is not approval of a link, wait, lane mask, or memory policy.
/// The discarded probe has no compute ABI users. Its unobserved prologue
/// is unrelated to the GS placement; only guest instructions supply rows.
pub fn access(graph: &OrdinaryGraph<'_>, users: u32) -> Result<Vec<RegisterAccess>, String> {
    checked_access(graph, users).map(|(rows, _)| rows)
}

fn checked_access(
    graph: &OrdinaryGraph<'_>,
    users: u32,
) -> Result<(Vec<RegisterAccess>, ProofSet), String> {
    if users > MAX_USERS {
        return Err("FAST user count".into());
    }
    let nodes = &graph.graph().nodes;
    let last = nodes.last().ok_or("FAST empty graph")?;
    if last.word + last.inst.words() > MAX_WORDS {
        return Err("FAST program words".into());
    }
    let nop = Isa::Ps5
        .decode(&[0xbf800000])
        .map_err(|_| "FAST probe NOP")?;
    let mut probe = Vec::new();
    let mut index = Vec::with_capacity(nodes.len());
    let mut end = 0;
    for node in nodes {
        probe.resize(probe.len() + (node.word - end), nop);
        index.push(probe.len());
        let i = node.inst;
        if matches!(i.name(), "EXP" | "S_SENDMSG")
            || i.encoding().name == "ENC_FLAT_GLBL"
            || graph.store_capacity.is_some() && Site::parse(&i).is_ok()
        {
            probe.resize(probe.len() + i.words(), nop);
        } else {
            probe.push(i);
        }
        end = node.word + i.words();
    }
    let layout = Layout::new(&probe).ok_or("FAST probe layout")?;
    for (node, &k) in nodes.iter().zip(&index) {
        if let Flow::Branch { taken, .. } | Flow::Jump(taken) = node.flow
            && layout.target(k) != Some(index[taken])
        {
            return Err("FAST probe branch".into());
        }
    }
    let run = |waves: u32| {
        let mut opt = Options::compute_wave(0, [waves * 64, 1, 1], 0, 0);
        opt.wave64 = true;
        opt.ieee = false;
        opt.compute_sdwa_dx10_clamp = Some(Contract::DX10_CLAMP);
        opt.float_mode = 0xc0;
        opt.workgroup.as_mut().expect("compute wave").lds_blocks = 1;
        conditional(&probe, &opt).map_err(|error| format!("FAST wave{waves} {error}"))
    };
    let mut one = run(1)?;
    let two = run(2)?;
    let rows = nodes
        .iter()
        .zip(index)
        .map(|(node, k)| {
            if one[k] != two[k] {
                return Err("FAST wave-dependent access".into());
            }
            let mut row = one[k].take().ok_or("FAST unknown register access")?;
            if graph.store_capacity.is_some()
                && let Ok(site) = Site::parse(&node.inst)
            {
                for r in site.reads() {
                    row.record(r, false);
                }
            } else {
                supplement(&node.inst, &mut row)?;
            }
            Ok(row)
        })
        .collect::<Result<Vec<_>, String>>()?;
    let proofs = fast_narrow::prove(graph.graph(), &rows)?;
    Ok((rows, proofs))
}

/// The scalar emitter need not use the policy dword. A checked read
/// still needs the complete descriptor, including that fourth word.
fn supplement(i: &Inst, row: &mut RegisterAccess) -> Result<(), &'static str> {
    match i.name() {
        "S_SENDMSG" => {
            if i.raw[0] != 0xbf900009 {
                return Err("FAST message");
            }
            row.record(Scalar(124), false);
        }
        "EXP" => {
            if i.field("COMPR") != Some(0) {
                return Err("FAST compressed export");
            }
            if i.field("VM") != Some(0) {
                return Err("FAST valid-mask export");
            }
            if i.raw[0] & 15 == 0 {
                return Err("FAST empty export");
            }
            row.record(Scalar(126), false);
            row.record(Scalar(127), false);
            for (bit, reg) in i.raw[1].to_le_bytes().into_iter().enumerate() {
                if i.raw[0] & (1 << bit) != 0 {
                    row.record(Vector(u32::from(reg)), false);
                }
            }
        }
        _ if i.encoding().name == "ENC_FLAT_GLBL" => fast_global::Load::parse(i)?.record(row),
        name if name.starts_with("S_BUFFER_LOAD_") => {
            let base = 2 * i.field("SBASE").ok_or("FAST descriptor base")?;
            for r in base..base + 4 {
                if !row.read.contains(&Scalar(r)) {
                    row.record(Scalar(r), false);
                }
            }
        }
        _ => {}
    }
    Ok(())
}
/// Static header controls. Wave size is a requested module domain, not
/// evidence of live VGT_SHADER_STAGES_EN or the number of waves.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Controls {
    rsrc1: u32,
    rsrc2: u32,
    position: u32,
    output: u32,
    config: u32,
}

impl Controls {
    pub fn from_tables(
        kind: u8,
        wave: WaveSize,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
    ) -> Result<Self, &'static str> {
        Self::check_tables(kind, wave, sh, ctx, false)
    }

    /// Single-phase Wave64 geometry. This is a separate conditional group
    /// domain, never the point-launch catalog or a vertex independence proof.
    pub fn unit_from_tables(
        kind: u8,
        wave: WaveSize,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
    ) -> Result<Self, &'static str> {
        Self::check_tables(kind, wave, sh, ctx, true)
    }

    fn check_tables(
        kind: u8,
        wave: WaveSize,
        sh: &BTreeMap<u32, u32>,
        ctx: &BTreeMap<u32, u32>,
        unit: bool,
    ) -> Result<Self, &'static str> {
        if kind != 2 {
            return Err("FAST stage");
        }
        if sh.contains_key(&0x48) {
            return Err("FAST vertex program");
        }
        if wave != WaveSize::Wave64 {
            return Err("FAST wave size");
        }
        if sh.get(&0xc8) != Some(&0) {
            return Err("FAST ES low");
        }
        if sh.get(&0xc9) != Some(&0) {
            return Err("FAST ES high");
        }
        let rsrc1 = *sh.get(&0x8a).ok_or("FAST missing GS RSRC1")?;
        let rsrc2 = *sh.get(&0x8b).ok_or("FAST missing GS RSRC2")?;
        let subgroup = *ctx.get(&0x2d3).ok_or("FAST missing subgroup")?;
        for (bits, expected, reason) in [
            (rsrc1 >> 12 & 255, 0xc0, "FAST FLOAT_MODE"),
            (rsrc1 >> 20 & 1, 0, "FAST PRIV"),
            (rsrc1 >> 21 & 1, 1, "FAST DX10_CLAMP"),
            (rsrc1 >> 22 & 1, 0, "FAST DEBUG_MODE"),
            (rsrc1 >> 23 & 1, 0, "FAST IEEE"),
            (rsrc1 >> 28 & 1, 0, "FAST RSRC1 bit 28"),
            (rsrc2 & 1, 0, "FAST SCRATCH_EN"),
            (rsrc2 & 64, 0, "FAST TRAP_PRESENT"),
            (rsrc2 & 0xff80, 0, "FAST EXCP_EN"),
            (rsrc2 >> 18 & 1, 0, "FAST OC_LDS_EN"),
            (rsrc2 >> 19 & 255, u32::from(!unit), "FAST LDS_SIZE"),
            (rsrc2 >> 28, 0, "FAST SHARED_VGPR_CNT"),
            (
                subgroup & 511,
                if unit { 1 } else { 128 },
                "FAST amplification",
            ),
            (subgroup >> 9, 0, "FAST subgroup controls"),
        ] {
            if bits != expected {
                return Err(reason);
            }
        }
        if ctx.get(&0x1c2) != Some(&1) {
            return Err("FAST index format");
        }
        if ctx.get(&0x2e4) != Some(&0) {
            return Err("FAST GS instances");
        }
        let key = Self {
            rsrc1,
            rsrc2,
            position: *ctx.get(&0x1c3).ok_or("FAST missing position format")?,
            output: *ctx.get(&0x207).ok_or("FAST missing output control")?,
            config: *ctx.get(&0x1b1).ok_or("FAST missing output config")?,
        };
        if key.users() > MAX_USERS {
            return Err("FAST user count");
        }
        Ok(key)
    }

    /// Only the factor-one constructor permits zero allocated blocks.
    pub fn single_phase(self) -> bool {
        self.rsrc2 >> 19 & 255 == 0
    }

    pub fn users(self) -> u32 {
        (self.rsrc2 >> 1 & 31) | (self.rsrc2 >> 22 & 32)
    }

    pub(in crate::lower) fn geometry(self) -> [u32; 4] {
        [1, self.position, self.output, self.config]
    }

    pub fn gs_resources(self) -> [u32; 2] {
        [self.rsrc1, self.rsrc2]
    }
}

/// Register counts are high-water marks, excluding special SGPRs.
#[derive(Debug)]
pub struct Limits {
    pub sgprs: u32,
    pub vgprs: u32,
    pub lds_words: u32,
    pub wave_variants: [u32; 2],
    pub slots: u32,
}

/// One static site, indexed by dense graph node. Not an issued export.
#[derive(Debug)]
pub struct Export {
    pub node: usize,
    pub target: u8,
    pub mask: u8,
}

/// These remain open even when every instruction probe succeeds.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Obligation {
    /// One direct, non-indexed AUTO point, one instance, zero offsets,
    /// no predicate, restart, stereo or streamout; triangle strip output.
    DirectPointDraw,
    /// Prove the actual factor-one group, topology, allocation limits,
    /// primitive order, vertex reuse and entry values. No point launch,
    /// group decomposition or independent vertex execution is implied.
    UnitGroupDraw,
    /// Match raw words, all header controls, Wave64 and FAST geometry
    /// at the draw. The static key never supplies missing live registers.
    MatchingProgramAndControls,
    NoSystemDebugger,
    /// Prove exactly one group, actual wave count, order, wave index and
    /// s3 including WaveInSubgroup, not just the amplification ceiling.
    WaveMembership,
    /// The entry ABI may require additional words even when guest-dead.
    /// No absent register, flag or lane becomes a zero initialization.
    EntryValues,
    UserPlacement,
    LaneReadiness,
    CounterRetirement,
    FloatSemantics,
    /// GLOBAL also requires 64-bit ADDRESS_MODE and mapped global (not LDS)
    /// spans. Every authorized copy must remain immutable through completion.
    ImmutableReadAuthority,
    DescriptorPolicy,
    LdsOwnershipAndVisibility,
    /// Validate sender, M0 packing, counts, reserved bits and capacity.
    OneReachedAllocation,
    /// A workgroup barrier does not prove another wave saw the request.
    AllocationVisibility,
    /// Validate masks, dense coverage, indices, order and winding.
    PhysicalSlots,
    LinkedOutputs,
    CapacityAndDisjointBindings,
    FaultFreeCommit,
    /// The original contains an opaque context control. Equality alone cannot authorize execution.
    UnknownContextEffect,
    /// Authorize every actual descriptor, index and byte; prove disjoint
    /// physical backing from all draw reads, targets and other live uses.
    StoreReadDisjointness,
    /// Prove whole-draw multiplicity and ordering across waves and groups.
    /// Commit once with raster results after all faults, or discard both.
    StoreOrderAndCommit,
}

/// Entry is a conservative set of required words. Every vector row
/// requires a supplied value for each possibly consumed incoming lane
/// until a separate path and lane proof narrows that requirement.
#[derive(Debug)]
pub struct Open {
    /// Set 1 binding 2, immutable graphics math ABI 3. Not evidence of supply.
    pub math_table_required: bool,
    /// Run-time NaN stop required; the observer does not discharge this.
    pub runtime_nan_stop_required: bool,
    pub entry: BTreeSet<Register>,
    pub request: usize,
    pub exports: Vec<Export>,
    pub required: &'static [Obligation],
}

/// An outstanding proof request, never permission to emit, dispatch or
/// publish. No ordinary compute prologue, default or slot stub is reusable.
#[derive(Debug)]
pub struct Contract<'a> {
    graph: OrdinaryGraph<'a>,
    controls: Controls,
    access: Vec<RegisterAccess>,
    pub(in crate::lower) narrow: ProofSet,
    limits: Limits,
    barrier: Option<usize>,
    open: Open,
}

impl<'a> Contract<'a> {
    pub const STAGE: Stage = Stage::Geometry;
    pub const WAVE: WaveSize = WaveSize::Wave64;
    pub const FLOAT_MODE: u8 = 0xc0;
    pub const IEEE: bool = false;
    pub const DX10_CLAMP: bool = true;

    /// Opt in to single-phase Wave64 graph checks, including guarded loops.
    /// As for `OrdinaryGraph::compare`, the caller must exclude debugger,
    /// privileged and trap execution. No store or launch authority follows.
    pub fn check_unit(
        original: &'a [u32],
        ordinary: &crate::cfg::Graph,
        controls: Controls,
    ) -> Result<Self, String> {
        if !controls.single_phase() {
            return Err("FAST unit controls".into());
        }
        let graph = OrdinaryGraph::compare_unit(original, ordinary)?;
        Self::check(graph, controls)
    }

    /// Opt in to bounded signed Wave64 pretests after exchange. Same ordinary
    /// launch requirements as `OrdinaryGraph::compare`. Only for conditional
    /// workers with converged lane and wait checks and group fault reduction.
    pub fn check_turn_guarded(
        original: &'a [u32],
        ordinary: &crate::cfg::Graph,
        controls: Controls,
    ) -> Result<Self, String> {
        if controls.single_phase() {
            return Err("FAST signed phase".into());
        }
        let graph = OrdinaryGraph::compare_turn_guarded(original, ordinary)?;
        let contract = Self::check(graph, controls)?;
        for guard in &contract.graph.guards {
            if let super::fast_graph::Limit::Signed { vector } = guard.limit {
                for k in guard.header..=guard.latch {
                    let row = &contract.access[k];
                    let i = contract.graph.graph().nodes[k].inst;
                    let mask_pair = k > guard.exit
                        && matches!(i.name(), "S_AND_SAVEEXEC_B64" | "S_MOV_B64")
                        && crate::cfg::scalar_writes(&i, WaveSize::Wave64) & (3 << 126) != 0;
                    let exec = row.write.contains(&Scalar(126)) || row.write.contains(&Scalar(127));
                    if row.write.contains(&Vector(vector))
                        || exec && !i.name().starts_with("V_CMPX_") && !mask_pair
                    {
                        return Err("FAST signed invariant".into());
                    }
                }
            }
        }
        Ok(contract)
    }

    pub fn check(graph: OrdinaryGraph<'a>, controls: Controls) -> Result<Self, String> {
        Self::check_inner(graph, controls, None)
    }

    /// Check the ordinary single-phase graph with a private issue before any
    /// guarded loop. As for `check_unit`, debugger and trap paths are excluded.
    pub fn check_unit_store_log(
        original: &'a [u32],
        ordinary: &crate::cfg::Graph,
        controls: Controls,
        capacity: u32,
    ) -> Result<Self, String> {
        if !controls.single_phase() {
            return Err("FAST store domain".into());
        }
        let nodes = &ordinary.nodes;
        if let Some(site) = nodes.iter().rposition(|n| n.inst.name().contains("STORE")) {
            for (k, node) in nodes.iter().enumerate() {
                for header in node.flow.successors().filter(|&to| to <= k) {
                    if (header..=k).contains(&site) {
                        return Err("FAST store inside loop".into());
                    }
                    if site > k {
                        return Err("FAST store after loop".into());
                    }
                }
            }
        }
        Self::check_store_log(
            OrdinaryGraph::compare_unit(original, ordinary)?,
            controls,
            capacity,
        )
    }

    /// Opt in to a private record stream, never guest memory. Requires one
    /// acyclic indexed store site and the unit domain. No host permission.
    pub fn check_store_log(
        graph: OrdinaryGraph<'a>,
        controls: Controls,
        capacity: u32,
    ) -> Result<Self, String> {
        if !controls.single_phase() {
            return Err("FAST store domain".into());
        }
        if !(1..=128).contains(&capacity) {
            return Err("FAST store capacity".into());
        }
        Self::check_inner(graph, controls, Some(capacity))
    }

    fn check_inner(
        mut graph: OrdinaryGraph<'a>,
        controls: Controls,
        capacity: Option<u32>,
    ) -> Result<Self, String> {
        graph.store_capacity = capacity;
        const fn required(draw: Obligation) -> [Obligation; 18] {
            use Obligation::*;
            [
                draw,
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
        }
        const POINT: [Obligation; 18] = required(Obligation::DirectPointDraw);
        const UNIT: [Obligation; 18] = required(Obligation::UnitGroupDraw);
        const STORES: [Obligation; 20] = {
            let mut list = [Obligation::StoreReadDisjointness; 20];
            let mut k = 0;
            while k < UNIT.len() {
                list[k] = UNIT[k];
                k += 1;
            }
            list[19] = Obligation::StoreOrderAndCommit;
            list
        };
        let barrier = if controls.single_phase() {
            unit_phase(&graph)?;
            None
        } else {
            Some(phase(&graph)?)
        };
        for node in &graph.graph().nodes {
            super::fast_lane::check(&node.inst)?;
        }
        let (rows, narrow) = checked_access(&graph, controls.users())?;
        if capacity.is_some() {
            Site::prove(graph.graph(), &rows)?;
        }
        let (request, exports) = slots(&graph, controls)?;
        let (limits, entry) = requirements(&graph, &rows, controls)?;
        let runtime_nan_stop_required = graph.graph().nodes.iter().any(|node| {
            let i = &node.inst;
            crate::lower::valu::wave_half::nan_select(i).is_some()
                || crate::lower::valu::wave_output::scaled_payload(i)
        });
        let math_table_required = graph
            .graph()
            .nodes
            .iter()
            .any(|node| table_requirement(&node.inst) == Some(true));
        Ok(Self {
            graph,
            controls,
            access: rows,
            narrow,
            limits,
            barrier,
            open: Open {
                math_table_required,
                runtime_nan_stop_required,
                entry,
                request,
                exports,
                required: if capacity.is_some() {
                    &STORES
                } else if controls.single_phase() {
                    &UNIT
                } else {
                    &POINT
                },
            },
        })
    }

    pub fn graph(&self) -> &OrdinaryGraph<'a> {
        &self.graph
    }
    pub fn controls(&self) -> Controls {
        self.controls
    }
    pub fn limits(&self) -> &Limits {
        &self.limits
    }
    /// Dense ordinal of the guest exchange, absent in the unit domain.
    pub fn barrier(&self) -> Option<usize> {
        self.barrier
    }
    /// The legacy inventory cannot represent typed image tables.
    pub fn requires_image_views(&self) -> bool {
        self.graph
            .graph()
            .nodes
            .iter()
            .any(|node| crate::lower::tx::fast_images::candidate(&node.inst))
    }
    pub fn access(&self) -> &[RegisterAccess] {
        &self.access
    }
    pub fn open(&self) -> &Open {
        &self.open
    }
}

pub(super) fn image(i: &Inst) -> bool {
    i.name() == "IMAGE_GET_RESINFO" && i.encoding().name == "ENC_MIMG"
        || crate::lower::tx::fast_images::candidate(i)
}

pub(super) fn observe_form(i: &Inst) -> Result<RegisterAccess, String> {
    let end = Isa::Ps5.decode(&[0xbf810000]).map_err(|e| e.to_string())?;
    let mut opt = Options::compute_wave(16, [64, 1, 1], 0, 0);
    opt.wave64 = true;
    opt.ieee = false;
    opt.compute_sdwa_dx10_clamp = Some(Contract::DX10_CLAMP);
    opt.float_mode = 0xc0;
    conditional(&[*i, end], &opt)
        .map_err(|e| e.to_string())?
        .into_iter()
        .next()
        .flatten()
        .ok_or_else(|| format!("{}: unknown register access", i.name()))
}

fn effect(i: &Inst) -> Result<(), &'static str> {
    let name = i.name();
    let enc = i.encoding().name;
    if crate::lower::tx::fast_images::candidate(i) {
        crate::lower::tx::fast_images::check(i)?;
    }
    if name == "IMAGE_SAMPLE_C_LZ" {
        return Err("FAST comparison depth view");
    }
    if enc.contains("MIMG") && !image(i) {
        return Err("FAST image");
    }
    if enc.contains("FLAT") {
        return fast_global::Load::parse(i).map(|_| ());
    }
    if name.contains("ATOMIC") {
        return Err("FAST atomic");
    }
    if name.contains("STORE") {
        return Err("FAST store");
    }
    if name.starts_with("S_WAITCNT_") && i.field("SDST") != Some(125) {
        return Err("FAST register wait");
    }
    match enc {
        "ENC_DS" if i.field("GDS") != Some(0) => Err("FAST GDS"),
        "ENC_DS" if matches!(name, "DS_READ_B32" | "DS_WRITE_B32") => Ok(()),
        "ENC_DS" if name.starts_with("DS_READ") || name.starts_with("DS_WRITE") => {
            Err("FAST LDS form")
        }
        "ENC_DS" => Err("FAST LDS atomic or exchange"),
        "ENC_SMEM" if !name.starts_with("S_LOAD_") && !name.starts_with("S_BUFFER_LOAD_") => {
            Err("FAST scalar memory effect")
        }
        "ENC_MUBUF" | "ENC_MTBUF"
            if !name.starts_with("BUFFER_LOAD_") && !name.starts_with("TBUFFER_LOAD_") =>
        {
            Err("FAST vector memory effect")
        }
        "ENC_MUBUF" if i.field("LDS") != Some(0) => Err("FAST buffer to LDS"),
        _ => Ok(()),
    }
}

/// No inter-wave exchange, including implicit transfers to LDS. The same
/// graph and issue-time effect checks still apply to every path.
fn unit_phase(graph: &OrdinaryGraph<'_>) -> Result<(), &'static str> {
    for node in &graph.graph().nodes {
        let i = &node.inst;
        if i.name() == "S_BARRIER" {
            return Err("FAST unit barrier");
        }
        if i.encoding().name == "ENC_DS"
            || i.name().starts_with("DS_")
            || i.name().contains("_LDS")
            || i.field("LDS").is_some_and(|bits| bits != 0)
        {
            return Err("FAST unit LDS");
        }
        if graph.store_capacity.is_some() && i.name().contains("STORE") {
            Site::parse(i)?;
        } else {
            effect(i)?;
        }
        if node.flow == Flow::End && i.raw[0] != 0xbf810000 {
            return Err("FAST END controls");
        }
    }
    Ok(())
}

/// OrdinaryGraph already rejects indirect exits, traps and non-forward
/// edges. Every finite path must end at END, after the same single site.
fn phase(graph: &OrdinaryGraph<'_>) -> Result<usize, &'static str> {
    let nodes = &graph.graph().nodes;
    let mut barrier = None;
    let mut write = false;
    let mut read = false;
    for (k, node) in nodes.iter().enumerate() {
        effect(&node.inst)?;
        match node.inst.name() {
            "S_BARRIER" => {
                if node.inst.raw[0] != 0xbf8a0000 {
                    return Err("FAST barrier controls");
                }
                if barrier.replace(k).is_some() {
                    return Err("FAST multiple barriers");
                }
            }
            "DS_WRITE_B32" => write = true,
            "DS_READ_B32" => read = true,
            _ => {}
        }
    }
    let barrier = barrier.ok_or("FAST missing barrier")?;
    if !write {
        return Err("FAST missing LDS write");
    }
    if !read {
        return Err("FAST missing LDS read");
    }
    for (k, node) in nodes.iter().enumerate() {
        if node.flow == Flow::End && node.inst.raw[0] != 0xbf810000 {
            return Err("FAST END controls");
        }
        if k < barrier && (node.flow == Flow::End || node.flow.successors().any(|to| to > barrier))
        {
            return Err("FAST bypassed barrier");
        }
    }
    Ok(barrier)
}

/// RDNA 2 §§11.1–11.4: TARGET selects the position vector, DONE marks
/// the final position issue. Preserve issue order, sources and EXEC at
/// each site. The second plane contains only consecutive clip distances
/// from zero, never miscellaneous or cull data (checked separately).
pub(in crate::lower) fn clip_pair(first: u32, last: u32) -> Option<u32> {
    match (first, last) {
        (0xf80000cf, 0xf80008d1 | 0xf80008d3 | 0xf80008df) => Some(last & 15),
        (0xf80000d1 | 0xf80000d3 | 0xf80000df, 0xf80008cf) => Some(first & 15),
        _ => None,
    }
}

/// A new pair must execute together or be skipped together. No branch
/// can enter its interior or leave early, including a jump to DONE.
fn together(graph: &OrdinaryGraph<'_>, first: usize, last: usize) -> bool {
    let nodes = &graph.graph().nodes;
    !graph.cyclic()
        && nodes[first..last]
            .iter()
            .all(|n| matches!(n.flow, Flow::Next(_)))
        && !nodes[..first]
            .iter()
            .any(|n| n.flow.successors().any(|k| first < k && k <= last))
}

fn slots(
    graph: &OrdinaryGraph<'_>,
    controls: Controls,
) -> Result<(usize, Vec<Export>), &'static str> {
    let mut request = None;
    let mut exports = Vec::new();
    for (node, site) in graph.graph().nodes.iter().enumerate() {
        let i = site.inst;
        match i.name() {
            "S_SENDMSG" if request.replace(node).is_some() => {
                return Err("FAST multiple allocations");
            }
            "EXP" => exports.push(Export {
                node,
                target: ((i.raw[0] >> 4) & 63) as u8,
                mask: (i.raw[0] & 15) as u8,
            }),
            _ => {}
        }
    }
    let request = request.ok_or("FAST missing allocation")?;
    let word = |e: &Export| graph.graph().nodes[e.node].inst.raw[0];
    if exports.first().map(word) != Some(0xf8000941) {
        return Err("FAST PRIM");
    }
    if exports[0].node < request {
        return Err("FAST export before allocation");
    }
    let clip = if let [_, a, b, ..] = exports.as_slice()
        && controls.single_phase()
        && (a.target == 13 || b.target == 13 && b.mask == 3)
        && let Some(mask) = clip_pair(word(a), word(b))
    {
        if !together(graph, a.node, b.node) {
            return Err("FAST split position pair");
        }
        Some(mask)
    } else {
        let second = exports.get(2).filter(|e| e.target == 13);
        let expected = if second.is_some() {
            0xf80000cf
        } else {
            0xf80008cf
        };
        if exports.get(1).map(word) != Some(expected) {
            return Err("FAST POS0");
        }
        if second.is_some_and(|b| !matches!(word(b), 0xf80008d1 | 0xf80008df)) {
            return Err("FAST POS1");
        }
        second.map(|b| u32::from(b.mask))
    };
    let params = &exports[2 + usize::from(clip.is_some())..];
    if params.len() > MAX_PARAMS {
        return Err("FAST PARAM capacity");
    }
    for (index, e) in params.iter().enumerate() {
        if e.target < 32 {
            return Err("FAST export target");
        }
        if e.target != 32 + index as u8 {
            return Err("FAST PARAM sequence");
        }
        if word(e) != 0xf8000000 | u32::from(e.target) << 4 | u32::from(e.mask) {
            return Err("FAST PARAM controls");
        }
    }
    if controls.position != if clip.is_some() { 0x44 } else { 4 } {
        return Err("FAST position format");
    }
    let output = clip.map_or(0, |mask| 0x400000 | mask);
    if controls.output != output {
        return Err("FAST output control");
    }
    let config = if params.is_empty() {
        128
    } else {
        2 * (params.len() as u32 - 1)
    };
    if controls.config != config {
        return Err("FAST output config");
    }
    Ok((request, exports))
}

/// Only unpredicated scalar definitions can kill an entry word here.
/// Retiring a pending load before use remains a separate obligation.
/// The first complete EXEC writer must itself dominate every use;
/// two partial writes or different writers on two arms do not qualify.
fn requirements(
    graph: &OrdinaryGraph<'_>,
    rows: &[RegisterAccess],
    controls: Controls,
) -> Result<(Limits, BTreeSet<Register>), &'static str> {
    let mut limits = Limits {
        sgprs: 0,
        vgprs: 0,
        lds_words: if controls.single_phase() { 0 } else { 128 },
        wave_variants: [1, 2],
        slots: 128,
    };
    let mut incoming = vec![None; rows.len()];
    incoming[0] = Some(BTreeSet::new());
    let mut entry = BTreeSet::new();
    let mut first = None;
    let exec = [Scalar(126), Scalar(127)];
    for (k, (node, row)) in graph.graph().nodes.iter().zip(rows).enumerate() {
        let mut defined = incoming[k].take().ok_or("FAST predecessor")?;
        for &r in row.read.union(&row.write) {
            match r {
                Scalar(n @ 0..=105) => limits.sgprs = limits.sgprs.max(n + 1),
                Scalar(106 | 107 | 124 | 126 | 127) | Register::Scc => {}
                Scalar(_) => return Err("FAST special SGPR"),
                Vector(n) if n >= 4 * ((controls.rsrc1 & 63) + 1) => {
                    return Err("FAST VGPR allocation");
                }
                Vector(n) => limits.vgprs = limits.vgprs.max(n + 1),
            }
        }
        entry.extend(row.read.difference(&defined).copied());
        if exec.iter().all(|r| row.write.contains(r)) && first.is_none() {
            first = Some(k);
        }
        let encoding = node.inst.encoding().name;
        if encoding.contains("SOP") || encoding == "ENC_SMEM" {
            defined.extend(row.write.iter().copied().filter(|r| !exec.contains(r)));
            if first == Some(k) && node.inst.field("SDST") == Some(126) {
                defined.extend(exec);
            }
        }
        for to in node.flow.successors() {
            if let Some(other) = &mut incoming[to] {
                other.retain(|r| defined.contains(r));
            } else {
                incoming[to] = Some(defined.clone());
            }
        }
    }
    if first.is_none() || exec.iter().any(|r| entry.contains(r)) {
        entry.extend(exec);
    }
    Ok((limits, entry))
}
