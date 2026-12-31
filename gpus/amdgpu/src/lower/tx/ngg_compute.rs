use super::{Inst, LowerError, Options, Res, Stage, Variant, translate, unsupported};

fn immediate(i: &Inst, src: u32) -> Option<u32> {
    match src {
        128..=192 => Some(src - 128),
        193..=208 => Some(192u32.wrapping_sub(src)),
        255 => i.field("LITERAL"),
        _ => None,
    }
}

fn prefix(n: u32) -> u32 {
    u32::MAX >> (32 - n)
}

pub(in crate::lower) fn lower(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    let g = o.workgroup.unwrap();
    let n = g.threads[0];
    if o.known_answer
        || o.wave64
        || o.user_sgprs != 0
        || o.ps_input_addr != 0
        || o.color_format != 0
        || o.combined_sampler
        || o.flat_param0
        || o.ngg_pos0_only
        || o.ngg_clip_mask != 0
        || g.threads != [n, 1, 1]
        || g.group_ids != 0
        || g.thread_components != 0
        || g.lds_blocks != 1
        || !(3..=32).contains(&n)
        || !n.is_multiple_of(3)
    {
        return Err(LowerError::Unsupported(
            "NGG group needs one wave32 AUTO triangle list and one LDS block".into(),
        ));
    }
    validate(p, n, &[5])?;
    let mut options = o.clone();
    options.stage = Stage::Compute;
    translate(p, &options, Variant::NggCompute(n))
}

pub(super) fn validate(p: &[Inst], n: u32, inputs: &[u8]) -> Res<()> {
    let [body @ .., pos, a, b, end] = p else {
        return Err(LowerError::Unsupported("NGG export tail".into()));
    };
    super::check_vertex_exports(&p[body.len()..])?;
    let mut exec = prefix(n);
    let mut defined = [0u32; 256];
    for &reg in inputs {
        defined[usize::from(reg)] = exec;
    }
    let mut address = [false; 256];
    let mut constant = [None; 256];
    let mut written = [false; 128];
    let mut barrier = false;
    let mut pending = false;
    let mut count = None;
    let mut allocated = false;
    let mut primitive = false;
    for i in body {
        let w = i.raw[0];
        let src = w & 511;
        let dst = (w >> 17 & 255) as usize;
        let second = (w >> 9 & 255) as usize;
        let ready = |v: usize| defined[v] & exec == exec;
        let name = i.name();
        if name.contains("STORE") || name.contains("ATOMIC") {
            return unsupported(i, "NGG guest store");
        }
        if pending && w != 0xbf8c0000 {
            return unsupported(i, "NGG LDS wait");
        }
        match name {
            "S_WAITCNT" if w == 0xbf8c0000 => pending = false,
            "S_BARRIER" if w == 0xbf8a0000 => barrier = true,
            "S_MOV_B64" if (w >> 16 & 127) == 126 => {
                let Some(mask) = immediate(i, w & 255) else {
                    return unsupported(i, "NGG EXEC source");
                };
                exec = mask;
            }
            "S_ADD_U32" if w >> 16 & 127 == 124 && count.is_none() => {
                let Some((x, y)) = immediate(i, w & 255).zip(immediate(i, w >> 8 & 255)) else {
                    return unsupported(i, "NGG allocation operands");
                };
                let m0 = x.wrapping_add(y);
                let vertices = m0 & 4095;
                if m0 >> 12 != 1 || !(3..=n).contains(&vertices) {
                    return unsupported(
                        i,
                        "NGG allocation beyond reservation or not one primitive",
                    );
                }
                count = Some(vertices);
            }
            "S_SENDMSG" if w == 0xbf900009 && count.is_some() && !allocated => allocated = true,
            "V_MOV_B32"
                if matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL")
                    && dst != 5
                    && (immediate(i, src).is_some() || matches!(src, 240..=248)) =>
            {
                defined[dst] |= exec;
                constant[dst] = immediate(i, src).filter(|_| exec & 1 != 0);
                address[dst] = false;
            }
            "V_LSHLREV_B32" | "V_AND_B32" | "V_OR_B32"
                if matches!(i.encoding().name, "ENC_VOP2" | "VOP2_INST_LITERAL")
                    && dst != 5
                    && immediate(i, src).is_some()
                    && ready(second) =>
            {
                defined[dst] |= exec;
                constant[dst] = None;
                address[dst] =
                    name == "V_LSHLREV_B32" && second == 5 && src == 130 && exec == prefix(n);
            }
            "DS_WRITE_B32" | "DS_READ_B32"
                if i.field("GDS") == Some(0)
                    && w & 3 == 0
                    && address[(i.raw[1] & 255) as usize]
                    && exec & !prefix(n) == 0 =>
            {
                let offset = (w & 65535) as usize / 4;
                let data = (i.raw[1] >> 8 & 255) as usize;
                let result = (i.raw[1] >> 24) as usize;
                let write = name == "DS_WRITE_B32";
                if write == barrier
                    || write && !ready(data)
                    || !write && result == 5
                    || offset + n as usize > written.len()
                {
                    return unsupported(i, "NGG LDS phase or bounds");
                }
                for lane in 0..n {
                    if exec & (1 << lane) != 0 {
                        let slot = &mut written[offset + lane as usize];
                        if !write && !*slot {
                            return unsupported(i, "NGG unwritten LDS");
                        }
                        *slot = true;
                    }
                }
                if !write {
                    defined[result] |= exec;
                    constant[result] = None;
                    address[result] = false;
                }
                pending = true;
            }
            "EXP" if w == 0xf8000941 && allocated && !primitive && exec == 1 => {
                let Some(indices) = constant[(i.raw[1] & 255) as usize] else {
                    return unsupported(i, "NGG unproved indices");
                };
                if indices >> 30 != 0
                    || [0, 10, 20]
                        .into_iter()
                        .any(|shift| (indices >> shift & 1023) >= count.unwrap())
                {
                    return unsupported(i, "NGG invalid triangle");
                }
                primitive = true;
            }
            _ => return unsupported(i, "NGG compute data flow"),
        }
    }
    if !primitive
        || pending
        || count.map(prefix) != Some(exec)
        || [pos, a, b].into_iter().any(|i| {
            i.raw[1]
                .to_le_bytes()
                .into_iter()
                .any(|v| defined[v as usize] & exec != exec)
        })
    {
        return unsupported(end, "NGG incomplete exports");
    }
    Ok(())
}
