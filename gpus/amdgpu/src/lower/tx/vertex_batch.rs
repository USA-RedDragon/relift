use super::wave_launch::WaveLaunch;
use super::{
    BUILTIN_VERTEX_INDEX, DECO_ARRAY_STRIDE, DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET,
    DECO_OFFSET, EXEC_LO, Inst, LowerError, Options, Res, STORAGE_BUFFER, STORAGE_INPUT,
    STORAGE_OUTPUT, Stage, Tx, Variant, inst, is_branch, layout, op, target, translate,
    unsupported,
};
use crate::{
    Isa,
    lower::{ABI_BASE_INSTANCE, ABI_USER_SGPR, Workgroup, fault},
};

pub(super) fn lower(p: &[Inst], o: &Options, group: Workgroup) -> Res<Vec<u32>> {
    lower_batch(p, o, group, false)
}

fn lower_batch(p: &[Inst], o: &Options, group: Workgroup, recorded: bool) -> Res<Vec<u32>> {
    if o.known_answer
        || o.user_sgprs > 32
        || o.combined_sampler
        || o.flat_param0
        || o.ps_input_addr != 0
        || group.threads != [if o.wave64 { 64 } else { 32 }, 1, 1]
        || group.group_ids != 0
        || group.thread_components != 0
        || group.lds_blocks != 0
        || p.iter().any(|i| i.isa != Isa::Ps5)
    {
        return Err(LowerError::Unsupported("PS5 dense vertex launch".into()));
    }
    check_exports(p)?;
    let mut options = o.clone();
    options.stage = Stage::Compute;
    translate(p, &options, Variant::VertexBatch { recorded })
}

/// Translate a vertex batch using one trusted launch record per compute workgroup.
/// Binding `WAVE_LAUNCH_BINDING` contains resident, entry EXEC and publish masks
/// as three low/high pairs, followed by one vertex ID per guest lane. The output
/// record index is the workgroup ordinal times wave width plus the guest lane.
/// This entry point does not infer lane placement from a Vulkan draw.
pub fn lower_ps5_recorded_vertex_batch(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    match o.workgroup {
        Some(group) if o.stage == Stage::Vertex => lower_batch(p, o, group, true),
        _ => Err(LowerError::Unsupported("PS5 recorded vertex launch".into())),
    }
}

/// RDNA 2 ISA §11.1: require one complete POS0 and two complete parameters
/// on the single exit edge. Guest writes need a separate publication contract.
pub fn check_exports(p: &[Inst]) -> Res<()> {
    let [body @ .., pos, a, b, end] = p else {
        return Err(LowerError::Unsupported(
            "vertex needs POS0, PARAM0, PARAM1".into(),
        ));
    };
    if end.name() != "S_ENDPGM" {
        return unsupported(end, "vertex termination");
    }
    for (i, tgt) in [(pos, 12), (a, 32), (b, 33)] {
        if i.name() != "EXP"
            || i.field("TGT") != Some(tgt)
            || i.field("EN") != Some(15)
            || i.field("DONE") != Some(u32::from(tgt == 12))
            || i.field("VM") != Some(0)
            || i.field("COMPR") != Some(0)
        {
            return unsupported(i, "vertex needs full POS0, PARAM0, PARAM1");
        }
    }
    let layout = layout(p)?;
    for (k, i) in body.iter().enumerate() {
        let name = i.name();
        if matches!(name, "EXP" | "S_ENDPGM" | "S_CODE_END")
            || is_branch(name) && target(p, &layout, k)? > body.len()
        {
            return unsupported(i, "vertex export bypass");
        }
        if name.contains("STORE")
            || name.contains("ATOMIC")
            || name.contains("WRITE") && !name.starts_with("V_WRITE")
        {
            return unsupported(i, "vertex memory publication");
        }
    }
    Ok(())
}

pub(super) struct Batch {
    base: u32,
    publish: [u32; 2],
    records: u32,
}

fn records(t: &mut Tx) -> u32 {
    let arr = t.m.id();
    inst(&mut t.m.types, op::TYPE_RUNTIME_ARRAY, &[arr, t.u32t]);
    t.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
    let st = t.m.t_struct_unique(&[arr]);
    t.m.deco(st, DECO_BLOCK, &[]);
    t.m.member_deco(st, 0, DECO_OFFSET, &[0]);
    let pt = t.m.t_ptr(STORAGE_BUFFER, st);
    let var = t.m.global(pt, STORAGE_BUFFER);
    t.m.deco(var, DECO_DESCRIPTOR_SET, &[0]);
    t.m.deco(var, DECO_BINDING, &[2]);
    t.interface.push(var);
    var
}

fn word(t: &mut Tx, records: u32, id: u32, k: u32) -> u32 {
    let start = t.opk(op::I_MUL, id, 12);
    let index = t.opk(op::I_ADD, start, k);
    let zero = t.cu(0);
    t.m.emit(op::ACCESS_CHAIN, t.pword, &[records, zero, index])
}

impl Batch {
    pub(super) fn begin(t: &mut Tx, users: u32, recorded: bool) -> Res<Self> {
        t.waves = Some(1);
        for k in 0..users {
            let value = t.load_word(ABI_USER_SGPR + k);
            t.set_sreg(k, value);
        }
        let ty = t.m.t_vec(t.u32t, 3);
        let var = t.io_var(STORAGE_INPUT, ty, None, Some(26));
        let id = t.m.emit(op::LOAD, ty, &[var]);
        let x = t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[id, 0]);
        let base = t.opk(op::I_MUL, x, t.width());
        let launch = if recorded {
            let (launch, source) = WaveLaunch::recorded(t, x);
            launch.begin(t, |t, lane| {
                let id = source.vertex_id(t, lane);
                t.set_vreg(0, lane, id);
            })?;
            launch
        } else {
            let count = t.load_word(ABI_BASE_INSTANCE);
            let launch = WaveLaunch::dense(t, base, count);
            launch.begin(t, |t, lane| {
                let id = t.op(op::I_ADD, base, lane);
                t.set_vreg(0, lane, id);
            })?;
            launch
        };
        Ok(Self {
            base,
            publish: launch.publish,
            records: records(t),
        })
    }

    pub(super) fn ngg(t: &mut Tx, n: u32) -> Res<Self> {
        let base = t.cu(0);
        let count = t.cu(n);
        let launch = WaveLaunch::dense(t, base, count);
        if t.wave64 {
            let index = t.io_var(STORAGE_INPUT, t.u32t, None, Some(29));
            let wave = t.ld(index);
            let payload = t.load_at(wave);
            let merged = t.opk(op::SHIFT_LEFT_LOGICAL, wave, 24);
            t.set_sreg(3, merged);
            t.set_vreg(5, base, payload);
        } else {
            launch.begin(t, |t, lane| t.set_vreg(5, lane, lane))?;
        }
        Ok(Self {
            base,
            publish: launch.publish,
            records: records(t),
        })
    }

    fn output(&self, t: &mut Tx, offset: u32, value: u32) {
        let ptr = word(t, self.records, self.base, offset);
        t.st(ptr, value);
    }

    pub(super) fn allocate(&self, t: &mut Tx) {
        let m0 = t.sreg(124);
        let prims = t.opk(op::SHIFT_RIGHT_LOGICAL, m0, 12);
        let indices = t.opk(op::I_MUL, prims, 3);
        let one = t.cu(1);
        let zero = t.cu(0);
        for (k, value) in [indices, one, zero, zero, zero].into_iter().enumerate() {
            self.output(t, 416 + k as u32, value);
        }
    }

    pub(super) fn primitive(&self, t: &mut Tx, i: &Inst) {
        let lane = t.cu(0);
        let packed = t.vreg(i.raw[1] & 255, lane);
        for k in 0..3 {
            let index = t.opk(op::SHIFT_RIGHT_LOGICAL, packed, k * 10);
            let index = t.opk(op::BITWISE_AND, index, 1023);
            self.output(t, 384 + k, index);
        }
    }

    pub(super) fn export(&self, t: &mut Tx, i: &Inst, ngg: bool) -> Res<()> {
        let offset = match i.field("TGT") {
            Some(12) => 0,
            Some(32) => 4,
            Some(33) => 8,
            _ => return unsupported(i, "dense vertex export"),
        };
        let exec = t.sreg(EXEC_LO);
        let mask = if ngg { exec } else { self.publish[0] };
        t.masked_lanes(mask, Some(self.publish[1]), |t, lane| {
            let active = t.source_active(exec, lane);
            let missing = t.selk(active, 0, fault::VERTEX_EXPORT);
            t.fault(missing);
            let id = t.op(op::I_ADD, self.base, lane);
            for (k, key) in ["VSRC0", "VSRC1", "VSRC2", "VSRC3"].iter().enumerate() {
                let Some(reg) = i.field(key) else {
                    return unsupported(i, "vertex source");
                };
                let ptr = word(t, self.records, id, offset + k as u32);
                let value = t.vreg(reg, lane);
                let zero = t.cu(0);
                let value = t.sel(active, value, zero);
                t.st(ptr, value);
            }
            Ok(())
        })
    }
}

/// Vertex reader for dense waves. Set 0 binding 2 is twelve words per
/// vertex, published by compute before the vertex shader reads it.
pub fn vertex_reader() -> Vec<u32> {
    let mut t = Tx::new(&Options::graphics(Stage::Vertex, 0, 0));
    let void = t.m.t_void();
    let fnt = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, fnt]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let records = records(&mut t);
    let vi = t.io_var(STORAGE_INPUT, t.i32t, None, Some(BUILTIN_VERTEX_INDEX));
    let id = t.m.emit(op::LOAD, t.i32t, &[vi]);
    let id = t.m.bitcast(t.u32t, id);
    let f = t.m.t_f32();
    let vec = t.m.t_vec(f, 4);
    for (k, (loc, builtin)) in [(None, Some(0)), (Some(0), None), (Some(1), None)]
        .into_iter()
        .enumerate()
    {
        let out = t.io_var(STORAGE_OUTPUT, vec, loc, builtin);
        let parts: [u32; 4] = std::array::from_fn(|j| {
            let ptr = word(&mut t, records, id, (4 * k + j) as u32);
            let bits = t.ld(ptr);
            t.m.bitcast(f, bits)
        });
        let value = t.m.emit(op::COMPOSITE_CONSTRUCT, vec, &parts);
        t.st(out, value);
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    t.finish(main, splice, true)
}
