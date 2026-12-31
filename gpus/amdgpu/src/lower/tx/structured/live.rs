//! PIX1 v1: compilation is conditional on the matching private draw contract.
use super::super::{
    DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET, DECO_OFFSET, STORAGE_BUFFER, fast_scalar,
};
use super::{
    Graph, Isa, Options, Res, SampledInputs, Schedule, Stage, Tx, facts, launch,
    normalize_pixel_wait, op, regions, stop,
};
use crate::cfg::WaveSize;
use crate::{Decode, Inst};
pub(super) mod exits;
mod images;
mod loops;
mod mrt;
mod reads;
mod slots;
mod start;
use crate::lower::{Register, RegisterAccess, pixel_hints};
use exits::Exits;

/// Exact table capacities and a shared iteration budget. Version one also
/// caps each acyclic segment at 4096 reachable guest instructions.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PixelLimits {
    pub ranges: u32,
    pub slots: u32,
    pub fuel: u32,
}

/// One-based memory ordinal; kind 1 scalar, 2 buffer, 3 global, 4 image.
/// The final graph node and original key determine the complete operation.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PixelSite {
    pub id: u32,
    pub kind: u32,
    pub dwords: u32,
    pub node: u32,
}

/// One-based use within the explicit, float-returning image table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PixelImageUse {
    pub id: u32,
    pub site: u32,
    pub opcode: u32,
    pub dmask: u32,
    pub dim: u32,
    pub image_sgpr: u32,
    pub sampler_sgpr: Option<u32>,
}

/// Requires fragment stores and atomics, Int64, RTE and signed-zero/Inf/NaN
/// preservation at FP32, plus fragment barycentrics iff indicated. All linked
/// channels require matching flat P0 or perspective center linkage, including
/// the exact packed halves. No texture or range is authorized here.
#[derive(Debug)]
pub struct PixelAot {
    pub fragment: Vec<u32>,
    pub user_mask: u32,
    /// Required CB_SHADER_MASK and SPI formats, indexed by location, not EXP order.
    pub shader_mask: u32,
    pub channels: [u32; 4],
    pub barycentric: bool,
    pub sites: Vec<PixelSite>,
    pub uses: Vec<PixelImageUse>,
    /// Required guest DIM plus comparison bit 8 per binding. Refuse unsupported views before packing.
    pub slot_views: Vec<u32>,
    pub limits: PixelLimits,
    /// Zero-based binding ordinal per original use for the exact profile.
    /// Empty for the dynamic profile or a shader without image operations.
    pub exact_slots: Vec<u32>,
    pub color_format: u32,
    pub depth_format: u32,
    /// Require the full immutable graphics ABI 3 bank at set 1, binding 2.
    pub math_bank: bool,
    /// Require exact SPI_PS_INPUT_ENA and SPI_PS_INPUT_ADDR, even for unused slots.
    pub ps_input_addr: u32,
    /// SPI_PS_IN_CONTROL.NUM_INTERP, not the number of referenced attributes.
    pub declared: u32,
    /// P0 attribute mask, requiring the first provoking vertex.
    pub flat: u32,
    /// Two bits per attribute for linked low and high half words.
    pub packed: u32,
}

impl PixelAot {
    /// Check the owner's implemented view classes before preparing any rows.
    /// This does not grant access to an image or prove a sampler policy.
    pub fn require_views(&self, supported: &[u32]) -> Res<()> {
        if self.slot_views.len() != self.limits.slots as usize {
            return Err(stop("PIX1 view capacity"));
        }
        for &dim in &self.slot_views {
            if !matches!(dim, 0..=3 | 5 | 257) || !supported.contains(&dim) {
                return Err(stop(&format!("PIX1 unsupported view DIM {dim}")));
            }
        }
        for usage in &self.uses {
            let class = usage.dim | (u32::from(usage.depth_compare()) << 8);
            if !self.slot_views.contains(&class) {
                return Err(stop("PIX1 missing view class"));
            }
        }
        Ok(())
    }
}

pub(super) struct Memory {
    pub(super) rows: Vec<Option<RegisterAccess>>,
    sites: Vec<PixelSite>,
    uses: Vec<PixelImageUse>,
    ids: Vec<Option<u32>>,
    images: Vec<Inst>,
    layout: slots::Layout,
}

impl Memory {
    fn collect(graph: &Graph, wide: bool, limits: PixelLimits, exact: bool) -> Res<Self> {
        let mut rows = vec![None; graph.nodes.len()];
        let mut sites = Vec::new();
        let mut uses = Vec::new();
        let mut ids = vec![None; graph.nodes.len()];
        let mut images = Vec::new();
        for (n, node) in graph.nodes.iter().enumerate() {
            let i = &node.inst;
            let (mut row, kind) = if reads::handles(i) {
                let kind = match i.encoding().name {
                    "ENC_SMEM" => 1,
                    "ENC_MUBUF" | "ENC_MTBUF" => 2,
                    "ENC_FLAT_GLBL" => 3,
                    _ => return Err(stop("PIX1 read class")),
                };
                (reads::access(i)?, kind)
            } else if i.encoding().name.contains("MIMG") {
                let (sgprs, vgprs, dst) = images::access(i)?;
                let mut row = RegisterAccess::default();
                for s in sgprs {
                    row.record(Register::Scalar(s), false);
                }
                for v in vgprs {
                    row.record(Register::Vector(v), false);
                }
                for d in dst {
                    row.record(Register::Vector(d), true);
                }
                let id = uses.len() as u32 + 1;
                let opcode = u32::from(i.op().opcode);
                let desc = i.raw[1];
                uses.push(PixelImageUse {
                    id,
                    site: sites.len() as u32 + 1,
                    opcode,
                    dmask: i.raw[0] >> 8 & 15,
                    dim: i.raw[0] >> 3 & 7,
                    image_sgpr: (desc >> 16 & 31) * 4,
                    sampler_sgpr: (!super::image_forms::samplerless(i.name()))
                        .then_some((desc >> 21 & 31) * 4),
                });
                ids[n] = Some(id);
                images.push(*i);
                (row, 4)
            } else {
                continue;
            };
            if kind != 1 {
                row.record(Register::Scalar(126), false);
                if wide {
                    row.record(Register::Scalar(127), false);
                }
            }
            sites.push(PixelSite {
                id: sites.len() as u32 + 1,
                kind,
                dwords: row.write.len() as u32,
                node: n as u32,
            });
            rows[n] = Some(row);
        }
        if (sites.len() == uses.len()) != (limits.ranges == 0) {
            return Err(stop("PIX1 range capacity"));
        }
        if !exact && images.is_empty() != (limits.slots == 0) {
            return Err(stop("PIX1 image capacity"));
        }
        Ok(Self {
            rows,
            sites,
            uses,
            ids,
            images,
            layout: slots::Layout::default(),
        })
    }
}

pub(super) struct Invocation<'a> {
    exits: Exits<'a>,
    table: Option<images::Table<'a>>,
    memory: &'a Memory,
    issue: u32,
    pub(super) fault: u32,
    fuel: u32,
    output: u32,
    real: u32,
}

impl<'a> Invocation<'a> {
    fn begin(t: &mut Tx, limits: PixelLimits, exits: Exits<'a>, memory: &'a Memory) -> Res<Self> {
        t.m.deco(t.buf, 24, &[]);
        t.m.deco(t.mem, 24, &[]);
        let block = t.m.t_struct_unique(&[t.u32t]);
        t.m.deco(block, DECO_BLOCK, &[]);
        t.m.member_deco(block, 0, DECO_OFFSET, &[0]);
        let output = t.io_var(STORAGE_BUFFER, block, None, None);
        t.m.deco(output, DECO_DESCRIPTOR_SET, &[1]);
        t.m.deco(output, DECO_BINDING, &[137]);
        let fault = t.var(0);
        let fuel = t.var(limits.fuel);
        let helper = t.helper_invocation();
        let inactive = t.m.emit(op::LOAD, t.boolt, &[helper]);
        let real = t.not_b(inactive);
        let mut this = Self {
            table: None,
            memory,
            exits,
            issue: t.var(1),
            fuel,
            fault,
            output,
            real,
        };
        this.exit_if(t, inactive);
        let length = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[t.buf, 0]);
        let wrong = t.testk(op::I_NOT_EQUAL, length, 48 + limits.ranges * 5);
        fast_scalar::reject(t, fault, wrong, 1 << 15);
        this.check(t);
        for (index, expected) in [
            (32, 0),
            (33, 0),
            (42, 2),
            (43, 48 + limits.ranges * 5),
            (44, 1),
            (45, limits.slots),
            (46, 0),
            (47, 0),
        ]
        .into_iter()
        .chain((34..42).filter(|_| limits.ranges == 0).map(|k| (k, 0)))
        {
            let actual = t.load_word(index);
            let bad = t.testk(op::I_NOT_EQUAL, actual, expected);
            fast_scalar::reject(t, fault, bad, 1 << 15);
        }
        this.check(t);
        if limits.ranges != 0 {
            reads::init(t, fault, limits.ranges)?;
            this.check(t);
        }
        if limits.slots != 0 {
            this.table = Some(if memory.layout.slots.is_empty() {
                images::Table::init(t, fault, limits.slots, &memory.images)?
            } else {
                images::Table::direct(t, fault, &memory.images, &memory.layout)?
            });
            this.check(t);
        }
        Ok(this)
    }

    pub(super) fn loop_body(
        &self,
        t: &mut Tx,
        body: impl FnOnce(&mut Tx, u32, u32) -> Res<()>,
    ) -> Res<()> {
        loops::emit(
            t,
            self.fuel,
            self.fault,
            |t, fault| self.report(t, fault),
            body,
        )
    }

    pub(super) fn report(&self, t: &mut Tx, fault: u32) {
        let bits = t.ld(fault);
        let failed = t.nz(bits);
        let publish = t.and_b(self.real, failed);
        t.guarded(publish, |t| {
            let zero = t.cu(0);
            let ptr = t.m.emit(op::ACCESS_CHAIN, t.pword, &[self.output, zero]);
            t.atomic(op::ATOMIC_OR, ptr, bits);
        });
    }

    fn exit_if(&self, t: &mut Tx, condition: u32) {
        let [abort, run] = [(); 2].map(|_| t.m.id());
        t.m.emit_void(op::SELECTION_MERGE, &[run, 0]);
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[condition, abort, run]);
        t.m.emit_void(op::LABEL, &[abort]);
        self.report(t, self.fault);
        t.m.emit_void(op::KILL, &[]);
        t.m.emit_void(op::LABEL, &[run]);
    }

    fn check(&self, t: &mut Tx) {
        let bits = t.ld(self.fault);
        let failed = t.nz(bits);
        self.exit_if(t, failed);
    }

    pub(super) fn condition(&self, t: &mut Tx, n: usize) -> Res<u32> {
        self.exits.condition(t, n, self.issue)
    }

    /// Keep small programs unchanged. For long ones avoid a chain of early
    /// exits that drivers can turn into deeply nested conditionals. Split a
    /// straight block after each read and guard the entire next span on the
    /// sticky fault. Flush before the trailing ALU, exports or control edge.
    pub(super) fn block(&self, t: &mut Tx, graph: &Graph, nodes: &[usize]) -> Res<()> {
        let read = |&n: &usize| self.memory.rows[n].is_some();
        let batch = self.memory.sites.len() > 64;
        let mut pending = false;
        for span in nodes.split_inclusive(|&n| {
            read(&n) || self.exits.action(n) != exits::Action::Ordinary || self.exits.kill_before(n)
        }) {
            let ends_read = span.last().is_some_and(read);
            if pending && !ends_read {
                self.check(t);
                pending = false;
            }
            let emit = |t: &mut Tx| {
                for &n in span {
                    let node = &graph.nodes[n];
                    if matches!(node.flow, super::Flow::Next(_)) {
                        self.instruction(t, n, &node.inst)?;
                    }
                }
                Ok(())
            };
            if pending {
                fast_scalar::guard(t, self.fault, emit)?;
            } else {
                emit(t)?;
            }
            pending = ends_read && batch;
            if ends_read && !batch {
                self.check(t);
            }
        }
        if pending {
            self.check(t);
        }
        Ok(())
    }

    fn instruction(&self, t: &mut Tx, n: usize, i: &Inst) -> Res<()> {
        if self.exits.emit_mask(t, n) {
            return Ok(());
        }
        if let Some(row) = &self.memory.rows[n] {
            let vector = row.read.contains(&Register::Scalar(126));
            let issued = if vector {
                let live = t.ld(self.issue);
                let exec = t.sreg(126);
                let active = t.op(op::BITWISE_AND, live, exec);
                let enabled = t.nz(active);
                t.and_b(self.real, enabled)
            } else {
                self.exits.scalar_issue(
                    t,
                    self.issue,
                    self.real,
                    i.encoding().name == "ENC_SMEM",
                )?
            };
            let lane = t.cu(0);
            t.when(issued, |t| {
                if let Some(id) = self.memory.ids[n] {
                    self.table
                        .as_ref()
                        .ok_or_else(|| stop("PIX1 image table"))?
                        .emit(t, lane, id)
                } else {
                    reads::emit(t, self.fault, lane, i)
                }
            })?;
            return Ok(());
        }
        if self.exits.kill_before(n) {
            let exec = t.sreg(126);
            let issued = self.exits.scalar_issue(t, self.issue, self.real, true)?;
            let zero = t.cu(0);
            let live = t.sel(issued, exec, zero);
            t.set_sreg(126, live);
            self.exits
                .guard_export(t, n, |t, fault| self.report(t, fault), self.fault)?;
        }
        if matches!(i.name(), "S_WAITCNT" | "S_NOP")
            || i.name() == "S_MOV_B32" && i.field("SDST") == Some(124)
        {
            return Ok(());
        }
        if matches!(i.name(), "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16") {
            return t.interpolate_linked_half(i);
        }
        facts::pixmath::emit(t, i)
    }
}

/// Instruction prefetch on immutable code has no visible effect. Project
/// that one-word hint to a NOP without granting memory readiness.
/// Emit only on an explicit request. The caller keys original code, these
/// options, declared linkage, limits and layout v1 together. It must prove
/// ENA=ADDR, standard single-sample positions, a full sample mask, fine
/// shading rate, late tests, exact output formats and masks, unit window
/// depth and private publication of all attachments only after a successful
/// fence and zero fault word.
pub fn lower_pixel_aot(
    words: &[u32],
    options: &Options,
    declared: u32,
    limits: PixelLimits,
) -> Res<PixelAot> {
    lower(words, options, declared, limits, false)
}

impl PixelLimits {
    /// Dynamic PIX1 plus conditional byte demands on the very same final graph.
    /// An error in any row precludes a complete plan. Images use separate sites.
    /// Neither an empty result nor an exact demand proves issue or authority.
    pub fn lower_with_demands(
        self,
        words: &[u32],
        options: &Options,
        declared: u32,
    ) -> Res<(PixelAot, Vec<pixel_hints::Demand>)> {
        let (program, graph) = compile(words, options, declared, self, false)?;
        let demands = pixel_hints::analyze(&graph, options.user_sgprs).map_err(stop)?;
        Ok((program, demands))
    }

    /// Same contract as lower_pixel_aot, but require a single authorized
    /// pair for each use across the entire draw. Key this distinct profile,
    /// exact_slots and the returned limits, not the requested slot ceiling.
    /// Bind every slot in first-use order, including on paths not taken.
    pub fn lower_exact(self, words: &[u32], options: &Options, declared: u32) -> Res<PixelAot> {
        lower(words, options, declared, self, true)
    }
}

fn lower(
    words: &[u32],
    options: &Options,
    declared: u32,
    limits: PixelLimits,
    exact: bool,
) -> Res<PixelAot> {
    compile(words, options, declared, limits, exact).map(|(program, _)| program)
}

fn compile(
    words: &[u32],
    options: &Options,
    declared: u32,
    mut limits: PixelLimits,
    exact: bool,
) -> Res<(PixelAot, Graph)> {
    if options.stage != Stage::Pixel
        || options.known_answer
        || options.workgroup.is_some()
        || !(2..=32).contains(&options.user_sgprs)
        || options.ps_live_inputs.is_some()
        || options.flat_param0
    {
        return Err(stop("PIX1 launch"));
    }
    start::validate(options.ps_input_addr)?;
    if options.float_mode != 0xc0
        || options.ieee
        || options.native_f32_flush
        || options.dx10_clamp.is_none()
        || options.compute_sdwa_dx10_clamp.is_some()
    {
        return Err(stop("PIX1 numeric mode"));
    }
    let ceiling = if exact { slots::MAX } else { 16 };
    if !(1..=65536).contains(&limits.fuel) || limits.ranges > 64 || limits.slots > ceiling {
        return Err(stop("PIX1 limits"));
    }
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("PIX1 decode or control"))?;
    let wave = if options.wave64 {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let mut graph = loops::project(&graph, words, wave)?.unwrap_or(graph);
    if graph.nodes.len() > 4096 {
        return Err(stop("PIX1 static work bound"));
    }
    for node in &mut graph.nodes {
        if node.inst.name() == "S_INST_PREFETCH" {
            node.inst = Isa::Ps5
                .decode(&[0xbf80_0000])
                .map_err(|_| stop("PIX1 prefetch projection"))?;
        }
        normalize_pixel_wait(&mut node.inst).map_err(stop)?;
        if node.inst.name().starts_with("V_INTERP_") {
            node.inst = SampledInputs::parameter(&node.inst).map_err(stop)?;
        }
    }
    start::project(&mut graph, options.ps_input_addr)?;
    let inputs = SampledInputs::prove(
        graph.nodes.iter().map(|n| &n.inst),
        declared,
        options.ps_input_addr,
    )
    .map_err(stop)?;
    start::linkage(&graph, options, &inputs)?;
    let exits = Exits::prove(&graph, wave)?;
    let plan = regions::build(&graph).map_err(|_| stop("PIX1 structure"))?;
    if plan.loops.len() > 64 {
        return Err(stop("PIX1 loop count"));
    }
    let (shader_mask, depth_format) = mrt::requirements(&graph, &exits, options.color_format)?;
    let mut launch_options = options.clone();
    launch_options.combined_sampler = false;
    let mut memory = Memory::collect(&graph, options.wave64, limits, exact)?;
    if exact {
        memory.layout = slots::plan(&graph, wave);
        let need = memory.layout.canonical.len() as u32;
        if need > limits.slots || memory.layout.slots.len() != memory.images.len() {
            return Err(stop("PIX1 exact slot capacity"));
        }
        limits.slots = need;
    }
    facts::prove_live(&graph, &plan, &launch_options, &exits, &memory)?;
    let mut t = Tx::buffers(&launch_options, 1, true);
    t.projected_masks = true;
    t.flush = true;
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let live = Invocation::begin(&mut t, limits, exits, &memory)?;
    t.flat_params = inputs.flat;
    let barycentric = inputs.channels != [0; 4];
    launch::emit(&mut t, &launch_options, !barycentric)?;
    let initial = t.bit(live.real);
    t.set_sreg(126, initial);
    let zero = t.cu(0);
    t.set_sreg(127, zero);
    let mut enabled = vec![0; graph.nodes.len()];
    for step in plan
        .root
        .iter()
        .chain(plan.loops.values().flat_map(|l| &l.body))
    {
        if let Some(node) = step.guard {
            enabled[node] = t.var(0);
        }
    }
    let schedule = Schedule {
        live: Some(live),
        peer_free: true,
        checked: None,
        graph: &graph,
        plan: &plan,
        enabled,
        exit: t.var(0),
        snapshot: None,
        samplers: Vec::new(),
        coverage: None,
        quad_lane: None,
    };
    schedule.scope(&mut t, &plan.root, None)?;
    t.m.emit_void(op::FUNCTION_END, &[]);
    let math_bank = facts::pixmath::bank(&t)?;
    if t.quad || t.sample_rate || t.barycentric != barycentric {
        return Err(stop("PIX1 undeclared resource"));
    }
    let slot_views = schedule
        .live
        .and_then(|invocation| invocation.table)
        .map(|table| table.slot_views)
        .unwrap_or_default();
    let program = PixelAot {
        fragment: t.finish(main, splice, false),
        user_mask: u32::MAX >> (32 - options.user_sgprs),
        shader_mask,
        channels: inputs.channels,
        barycentric,
        sites: memory.sites,
        uses: memory.uses,
        slot_views,
        exact_slots: memory.layout.slots,
        limits,
        color_format: options.color_format,
        depth_format,
        math_bank,
        ps_input_addr: options.ps_input_addr,
        declared,
        flat: inputs.flat,
        packed: inputs.packed,
    };
    Ok((program, graph))
}
