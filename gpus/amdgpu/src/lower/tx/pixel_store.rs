use super::{
    DECO_BINDING, DECO_DESCRIPTOR_SET, LowerError, Options, Res, STORAGE_INPUT, Stage, Tx, op,
};
use crate::{Inst, Isa};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Value {
    Position(usize),
    Coordinate(usize),
    Endpoint(u32),
}

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(format!("pixel store {reason}"))
}

fn saved_pair(save: &Inst, store: &Inst) -> Res<u32> {
    let dst = save.field("SDST").ok_or_else(|| stop("mask destination"))?;
    let image = 4 * ((store.raw[1] >> 16) & 31);
    if save.name() != "S_AND_SAVEEXEC_B64"
        || save.field("SSRC0") != Some(106)
        || dst > 104
        || !dst.is_multiple_of(2)
        || (dst < image + 8 && image < dst + 2)
    {
        return Err(stop("mask destination"));
    }
    Ok(dst)
}

type Cases<'a> = Vec<(u32, &'a Inst)>;

fn partition<'a>(
    mut body: &'a [Inst],
    terminal: u32,
    store: &Inst,
) -> Res<(&'a [Inst], Cases<'a>)> {
    let mut cases = Vec::new();
    while let [prefix @ .., cmp, save, branch, write, restore] = body {
        if write.name() != "IMAGE_STORE" {
            break;
        }
        if write.raw[0] != 0xf0200f08 || write.raw[1] >> 21 != 0 {
            return Err(stop("requires full 2D IMAGE_STORE"));
        }
        if write.raw[1] >> 16 != store.raw[1] >> 16 {
            return Err(stop("unproved image alias"));
        }
        let dst = saved_pair(save, store)?;
        if restore.raw[0] != (0xbefe0400 | dst) {
            return Err(stop("requires matching EXEC restore"));
        }
        if branch.raw[0] != 0xbf880002 {
            return Err(stop("unproved guarded write order"));
        }
        let w = cmp.raw[0];
        if cmp.name() != "V_CMP_EQ_U32"
            || w >> 17 != 0x3ec2
            || (w ^ terminal) & 0x1fe00 != 0
            || !(128..=192).contains(&(w & 511))
        {
            return Err(stop("unproved coordinate partition"));
        }
        let key = (w & 511) - 128;
        if key >= (terminal & 511) - 128 || cases.iter().any(|&(k, _)| k == key) {
            return Err(stop("overlapping pixel writes"));
        }
        cases.push((key, write));
        body = prefix;
    }
    Ok((body, cases))
}

pub fn lower_pixel_store(program: &[Inst], users: u32) -> Res<(Vec<u32>, u32, u32)> {
    let [null, body @ .., store, end] = program else {
        return Err(stop("shape"));
    };
    if program.iter().any(|i| i.isa != Isa::Ps5)
        || null.raw[0] != 0xf8001890
        || end.name() != "S_ENDPGM"
        || store.name() != "IMAGE_STORE"
        || store.raw[0] != 0xf0200f08
        || store.raw[1] >> 21 != 0
    {
        return Err(stop("requires a terminal full 2D IMAGE_STORE"));
    }
    let (body, terminal) = match body {
        [prefix @ .., cmp, save, branch]
            if cmp.name() == "V_CMP_LE_U32"
                && cmp.raw[0] >> 17 == 0x3ec3
                && (128..=192).contains(&(cmp.raw[0] & 511))
                && save.name() == "S_AND_SAVEEXEC_B64"
                && save.field("SSRC0") == Some(106)
                && branch.raw[0] == 0xbf880002 =>
        {
            saved_pair(save, store)?;
            (prefix, Some(cmp.raw[0]))
        }
        _ => (body, None),
    };
    let (body, cases) = match terminal {
        Some(w) => partition(body, w, store)?,
        None => (body, Vec::new()),
    };
    if body.iter().any(|i| i.name() == "IMAGE_STORE") {
        return Err(stop("unproved image alias and write order"));
    }
    let mut regs = [None; 256];
    regs[2] = Some(Value::Position(0));
    regs[3] = Some(Value::Position(1));
    let mut descriptor = None;
    let mut ready = false;
    let mut predicates = Vec::new();
    let mut saved = false;
    let mut whole = false;
    for i in body {
        let w = i.raw[0];
        let dst = ((w >> 17) & 255) as usize;
        let src = (w & 255) as usize;
        match i.name() {
            "S_INST_PREFETCH" | "S_NOP" => (),
            "S_MOV_B64" if w == 0xbeea047e && !saved => saved = true,
            "S_WQM_B64" if w == 0xbefe0a7e && saved && !whole => whole = true,
            "S_MOV_B64" if w == 0xbefe046a && whole => {
                whole = false;
                saved = false;
            }
            "S_LOAD_DWORDX8"
                if descriptor.is_none()
                    && w & !0x1fff == 0xf40c0000
                    && i.raw[1] & !0xffffc == 0xfa000000 =>
            {
                let pair = 2 * (w & 63);
                let target = (w >> 6) & 127;
                if pair + 1 >= users || target > 96 || target != 4 * ((store.raw[1] >> 16) & 31) {
                    return Err(stop("descriptor registers"));
                }
                descriptor = Some((pair, i.raw[1] & 0xffffc));
            }
            "S_WAITCNT" if w == 0xbf8cc07f || w == 0xbf8c0000 => ready = descriptor.is_some(),
            "V_CVT_U32_F32" if w & 0xfe01ff00 == 0x7e000f00 => {
                let Some(Value::Position(axis)) = regs[src] else {
                    return Err(stop("conversion source"));
                };
                regs[dst] = Some(Value::Coordinate(axis));
            }
            "V_MOV_B32" if w & 0xfe01fe00 == 0x7e000200 => {
                regs[dst] = match w & 511 {
                    128 => Some(Value::Endpoint(0)),
                    242 => Some(Value::Endpoint(1.0f32.to_bits())),
                    256..=511 => regs[src],
                    _ => return Err(stop("data source")),
                };
            }
            "V_CMPX_LE_U32" if !saved && w >> 17 == 0x3ed3 && (128..=192).contains(&(w & 511)) => {
                let Some(Value::Coordinate(axis)) = regs[((w >> 9) & 255) as usize] else {
                    return Err(stop("mask source"));
                };
                predicates.push((axis, (w & 511) - 128));
            }
            _ => return Err(stop(i.name())),
        }
    }
    if saved {
        return Err(stop("requires exact EXEC restore before write"));
    }
    if let Some(w) = terminal {
        let Some(Value::Coordinate(axis)) = regs[((w >> 9) & 255) as usize] else {
            return Err(stop("mask source"));
        };
        predicates.push((axis, (w & 511) - 128));
    }
    let (pair, offset) = descriptor
        .filter(|_| ready)
        .ok_or_else(|| stop("descriptor wait"))?;
    let rgba = channels(store, &regs)?;
    let variants = cases
        .into_iter()
        .map(|(key, write)| Ok((key, channels(write, &regs)?)))
        .collect::<Res<Vec<_>>>()?;
    Ok((emit(&predicates, rgba, &variants), pair, offset))
}

fn channels(store: &Inst, regs: &[Option<Value>]) -> Res<[u32; 4]> {
    let addr = (store.raw[1] & 255) as usize;
    if regs.get(addr..addr + 2)
        != Some(&[Some(Value::Coordinate(0)), Some(Value::Coordinate(1))][..])
    {
        return Err(stop("requires pixel XY"));
    }
    let data = ((store.raw[1] >> 8) & 255) as usize;
    let mut rgba = [0; 4];
    for (channel, value) in rgba.iter_mut().enumerate() {
        let Some(Some(Value::Endpoint(bits))) = regs.get(data + channel) else {
            return Err(stop("undefined or non-endpoint channel"));
        };
        *value = *bits;
    }
    Ok(rgba)
}

fn emit(predicates: &[(usize, u32)], rgba: [u32; 4], variants: &[(u32, [u32; 4])]) -> Vec<u32> {
    const HELPER_INVOCATION: u32 = 23;
    const FRAG_COORD: u32 = 15;
    const RGBA8: u32 = 4;
    let mut t = Tx::new(&Options::graphics(Stage::Pixel, 0, 0));
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let float = t.m.t_f32();
    let vec4 = t.m.t_vec(float, 4);
    let position = t.io_var(STORAGE_INPUT, vec4, None, Some(FRAG_COORD));
    let helper = t.io_var(STORAGE_INPUT, t.boolt, None, Some(HELPER_INVOCATION));
    let image = t.m.t_image([float, 1, 0, 0, 0, 2, RGBA8]);
    let var = t.io_var(0, image, None, None);
    t.m.deco(var, DECO_DESCRIPTOR_SET, &[1]);
    t.m.deco(var, DECO_BINDING, &[8]);
    let is_helper = t.m.emit(op::LOAD, t.boolt, &[helper]);
    let mut active = t.not_b(is_helper);
    let pos = t.m.emit(op::LOAD, vec4, &[position]);
    let xy = [0, 1].map(|axis| {
        let component = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, axis]);
        t.un(op::CONVERT_F_TO_U, component)
    });
    let mut selections = Vec::new();
    for (index, &(axis, threshold)) in predicates.iter().enumerate() {
        let mut keep = t.testk(op::U_GREATER_THAN_EQUAL, xy[axis], threshold);
        if index + 1 == predicates.len() {
            for &(key, channels) in variants {
                let matched = t.testk(op::I_EQUAL, xy[axis], key);
                keep = t.or_b(keep, matched);
                selections.push((matched, channels));
            }
        }
        active = t.and_b(active, keep);
    }
    let write = t.m.id();
    let join = t.m.id();
    t.m.emit_void(op::SELECTION_MERGE, &[join, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[active, write, join]);
    t.m.emit_void(op::LABEL, &[write]);
    let dst = t.m.emit(op::LOAD, image, &[var]);
    let vec2 = t.m.t_vec(t.u32t, 2);
    let coords = t.m.emit(op::COMPOSITE_CONSTRUCT, vec2, &xy);
    let mut values = rgba.map(|bits| t.m.c_f32(bits));
    for (matched, channels) in selections {
        for (value, bits) in values.iter_mut().zip(channels) {
            let selected = t.m.c_f32(bits);
            *value = t.m.select(float, matched, selected, *value);
        }
    }
    let texel = t.m.emit(op::COMPOSITE_CONSTRUCT, vec4, &values);
    t.m.emit_void(op::IMAGE_WRITE, &[dst, coords, texel]);
    t.m.emit_void(op::BRANCH, &[join]);
    t.m.emit_void(op::LABEL, &[join]);
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    t.finish(main, splice, true)
}
