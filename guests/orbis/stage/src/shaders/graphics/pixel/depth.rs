use super::{Inst, State, Value};

pub(in crate::shaders::graphics) fn bounded_bits(bits: u32) -> bool {
    bits == 0 || (0x0080_0000..=0x3f80_0000).contains(&bits)
}

fn inline_depth(i: &Inst, source: u32) -> bool {
    match source {
        128 | 240 | 242 | 248 => true,
        255 => i.field("LITERAL").is_some_and(bounded_bits),
        _ => false,
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Exec {
    Entry,
    Saved(u32),
    Whole(u32),
    Restored,
}

pub(in crate::shaders::graphics) fn retirement(
    program: &[Inst],
) -> Result<Option<&[Inst]>, String> {
    let [live @ .., clear, empty, end] = program else {
        return Ok(None);
    };
    if empty.raw[0] != 0xf8001880 || empty.name() != "EXP" {
        return Ok(None);
    }
    let [prefix @ .., cmp, mask, branch, restore, export, stop] = live else {
        return Err("MRTZ missing retirement sequence".into());
    };
    let dst = mask.field("SDST").ok_or("MRTZ missing survivor mask")?;
    if clear.raw[0] != 0xbefe0480
        || end.raw[0] != 0xbf810000
        || stop.raw[0] != 0xbf810000
        || export.raw[0] != 0xf8001881
        || mask.name() != "S_ANDN2_B64"
        || dst > 106
        || !dst.is_multiple_of(2)
        || mask.field("SSRC0") != Some(126)
        || mask.field("SSRC1") != Some(106)
        || branch.name() != "S_CBRANCH_SCC0"
        || relift_gpu_amdgpu::cfg::Layout::new(program).and_then(|l| l.target(prefix.len() + 2))
            != Some(live.len())
        || restore.raw[0] != 0xbefe0400 | dst
        || cmp.name() != "V_CMP_LT_F32"
        || cmp.encoding().name != "ENC_VOPC"
    {
        return Err("MRTZ requires EXEC minus compare, SCC0 to clear and empty VM exit".into());
    }
    if !prefix.iter().any(|i| i.encoding().name == "ENC_SMEM")
        || prefix.iter().any(|i| {
            !matches!(
                i.name(),
                "S_INST_PREFETCH"
                    | "S_NOP"
                    | "S_LOAD_DWORDX4"
                    | "S_BUFFER_LOAD_DWORD"
                    | "S_WAITCNT"
                    | "S_ADD_I32"
                    | "S_AND_B32"
                    | "V_CVT_F32_U32"
                    | "V_MADMK_F32"
                    | "V_MUL_F32"
                    | "V_FRACT_F32"
            )
        })
    {
        return Err(
            "MRTZ retirement needs straight scalar snapshot and position arithmetic".into(),
        );
    }
    Ok(Some(live))
}

pub(in crate::shaders::graphics) fn projected(
    body: &[Inst],
    export: &Inst,
    users: u32,
    clamp: bool,
    launch: super::Launch,
    interpolate: bool,
    retire: bool,
) -> Result<(Vec<Inst>, u32, u32), String> {
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    };
    let mut incoming = [0u32; 256];
    let mut position = 0;
    for bit in 8..=10 {
        if let Some(reg) = launch.vgpr(bit) {
            state.values[reg as usize] = Value::Ready;
            incoming[reg as usize] = 1 << bit;
        }
    }
    let mut bounded = [false; 256];
    let mut masks = 0u128;
    let mut pending = 0u128;
    let mut primitive_live = true;
    let mut normalized = Vec::with_capacity(body.len() + 2);
    let mut needs_clamp = false;
    let mut flags = if interpolate { 256 } else { 4 };
    let mut exec = Exec::Entry;
    let quad = body.iter().any(|i| i.encoding().name.ends_with("DPP16"));
    for i in body {
        let word = i.raw[0];
        if quad && matches!(exec, Exec::Entry | Exec::Saved(_)) && i.name().starts_with("V_") {
            return Err("depth-only quad producer before WQM".into());
        }
        match i.name() {
            "V_MOV_B32" | "V_SUB_F32" if i.encoding().name.ends_with("DPP16") => {
                if !matches!(exec, Exec::Whole(_))
                    || relift_gpu_amdgpu::lower::quad_broadcast_lane(i).is_none()
                {
                    return Err("depth-only quad needs WQM and a proven broadcast".into());
                }
                let subtract = i.name() == "V_SUB_F32";
                if subtract {
                    let rhs = word >> 9 & 255;
                    state.require(rhs)?;
                    position |= incoming[rhs as usize];
                }
                let src = (i.raw[1] & 255) as usize;
                let dst = (word >> 17 & 255) as usize;
                state.require(src as u32)?;
                if matches!(state.values[dst], Value::First(_)) {
                    return Err("depth-only quad overwrites P1".into());
                }
                position |= incoming[src];
                incoming[dst] = 0;
                bounded[dst] = !subtract && bounded[src];
                state.values[dst] = Value::Ready;
                flags |= 2048;
            }
            "S_NOP" | "S_INST_PREFETCH" => continue,
            "S_WAITCNT" if word & 0x3f00 == 0 => {
                state.scalars |= pending;
                pending = 0;
                continue;
            }
            n if i.encoding().name == "ENC_SMEM"
                && (n.starts_with("S_LOAD_DWORD") || n.starts_with("S_BUFFER_LOAD_DWORD")) =>
            {
                let dst = word >> 6 & 127;
                let width = 1 << (word >> 18 & 7);
                if dst + width > 108 {
                    return Err("depth-only scalar load destination".into());
                }
                let span = ((1u128 << width) - 1) << dst;
                if pending & span != 0
                    || interpolate && !state.primitive && span & (1 << users) != 0
                    || matches!(exec, Exec::Saved(s) | Exec::Whole(s) if span & (3 << s) != 0)
                {
                    return Err("depth-only scalar load clobber".into());
                }
                primitive_live &= span & (1 << users) == 0;
                masks &= !(span | span >> 1);
                state.scalars &= !span;
                pending |= span;
            }
            "S_ADD_I32" | "S_AND_B32" if retire => {
                let dst = word >> 16 & 127;
                let ready =
                    |r| state.scalar(r, false) || r == 107 && state.scalars & (1 << 107) != 0;
                if dst > 107
                    || pending & (1 << dst) != 0
                    || !ready(word & 255)
                    || !ready(word >> 8 & 255)
                {
                    return Err("MRTZ retirement unavailable scalar operand or destination".into());
                }
                state.scalars |= 1 << dst;
            }
            "S_MOV_B32" if word == 0xbefc0300 | users && primitive_live => {
                state.primitive = true;
                continue;
            }
            "S_MOV_B64" if exec == Exec::Entry && word & 0xff80ffff == 0xbe80047e => {
                let pair = word >> 16 & 127;
                if pair + 1 > 105
                    || interpolate && !state.primitive && (pair..=pair + 1).contains(&users)
                    || !pair.is_multiple_of(2)
                    || pending & (3 << pair) != 0
                {
                    return Err("depth-only EXEC save register pair".into());
                }
                primitive_live &= !(pair..=pair + 1).contains(&users);
                state.scalars &= !(3 << pair);
                masks &= !(1 << pair);
                exec = Exec::Saved(pair);
                continue;
            }
            "S_WQM_B64" if word == 0xbefe0a7e => {
                let Exec::Saved(pair) = exec else {
                    return Err("depth-only WQM without a saved EXEC".into());
                };
                exec = Exec::Whole(pair);
                continue;
            }
            "S_MOV_B64" => {
                if exec != Exec::Whole(word & 255) || word & !255 != 0xbefe0400 {
                    return Err("depth-only EXEC restore".into());
                }
                exec = Exec::Restored;
                continue;
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                flags |= state.interpolate_center(i, true)?;
                let dst = word >> 18 & 255;
                bounded[dst as usize] = false;
                incoming[dst as usize] = 0;
            }
            name if matches!(
                i.encoding().name,
                "VOP2_VOP_SDWA" | "VOPC_VOP_SDWA_SDST_ENC"
            ) =>
            {
                let z = i.raw[1];
                let compare = matches!(
                    name,
                    "V_CMP_LT_F32" | "V_CMP_GT_F32" | "V_CMP_GE_F32" | "V_CMP_NEQ_F32"
                ) && i.encoding().name == "VOPC_VOP_SDWA_SDST_ENC"
                    && z & 0x7f7f_0000 == 0x0606_0000
                    && (z & 0xff00 == 0 || i.field("SD") == Some(1));
                let select = name == "V_CNDMASK_B32";
                let saturate = relift_gpu_amdgpu::lower::ps5_pixel_sdwa_clamp(i);
                if !(compare
                    || saturate
                    || (select || matches!(name, "V_MUL_F32" | "V_ADD_F32" | "V_MAX_F32"))
                        && z & 0x4f4f_ff00 == 0x0606_0600)
                {
                    return Err("depth-only SDWA requires DWORD inputs and output".into());
                }
                if select && masks & (1 << 106) == 0 {
                    return Err("depth-only SDWA undefined condition mask".into());
                }
                let mut unit = select && z & 0x1010_0000 == 0;
                for (reg, scalar) in [(z & 255, z >> 23 & 1), (word >> 9 & 255, z >> 31)] {
                    if scalar == 0 {
                        state.require(reg)?;
                        position |= incoming[reg as usize];
                        unit &= bounded[reg as usize];
                    } else if !matches!(reg, 128..=208 | 240..=248)
                        && (reg > 107 || state.scalars & (1 << reg) == 0)
                    {
                        return Err("depth-only SDWA unavailable scalar".into());
                    } else {
                        unit &= inline_depth(i, reg);
                    }
                }
                if compare {
                    let dst = if i.field("SD") == Some(1) {
                        i.field("SDST").ok_or("missing SDWA mask destination")?
                    } else {
                        106
                    };
                    if dst > 106
                        || !dst.is_multiple_of(2)
                        || pending & (3 << dst) != 0
                        || matches!(exec, Exec::Saved(s) | Exec::Whole(s) if dst == s)
                    {
                        return Err("depth-only SDWA compare destination".into());
                    }
                    primitive_live &= !(dst..=dst + 1).contains(&users);
                    state.scalars &= !(3 << dst);
                    masks |= 1 << dst;
                    normalized.push(*i);
                    continue;
                }
                let dst = (word >> 17 & 255) as usize;
                if matches!(state.values[dst], Value::First(_)) {
                    return Err("depth-only SDWA overwrites P1".into());
                }
                incoming[dst] = 0;
                state.values[dst] = Value::Ready;
                bounded[dst] = unit || saturate && clamp;
                needs_clamp |= saturate;
            }
            name => {
                let enc = i.encoding().name;
                let vop3 = matches!(enc, "ENC_VOP3" | "VOP3_INST_LITERAL");
                let compare = matches!(
                    name,
                    "V_CMP_GE_F32" | "V_CMP_NEQ_F32" | "V_CMP_GT_F32" | "V_CMP_LT_F32"
                );
                let conditional = name == "V_CNDMASK_B32";
                let arithmetic = matches!(
                    name,
                    "V_ADD_F32"
                        | "V_SUB_F32"
                        | "V_MUL_F32"
                        | "V_MAC_F32"
                        | "V_MADMK_F32"
                        | "V_MAX_F32"
                );
                if !(compare && (vop3 || matches!(enc, "ENC_VOPC" | "VOPC_INST_LITERAL"))
                    || (conditional || arithmetic)
                        && (vop3 || matches!(enc, "ENC_VOP2" | "VOP2_INST_LITERAL"))
                    || retire
                        && name == "V_CVT_F32_U32"
                        && matches!(enc, "ENC_VOP1" | "VOP1_INST_LITERAL")
                    || name == "V_FRACT_F32"
                        && (vop3 || matches!(enc, "ENC_VOP1" | "VOP1_INST_LITERAL"))
                    || name == "V_SQRT_F32"
                        && enc == "ENC_VOP1"
                        && i.field("SRC0").is_some_and(|s| s >= 256)
                    || name == "V_MOV_B32" && matches!(enc, "ENC_VOP1" | "VOP1_INST_LITERAL"))
                {
                    return Err(format!("depth-only unsupported {name} {enc}"));
                }
                let saturate = i.field("CLAMP") == Some(1);
                if i.field("OP_SEL").unwrap_or(0) != 0
                    || saturate && (!arithmetic || !clamp)
                    || conditional
                        && ["ABS", "NEG", "OMOD"]
                            .into_iter()
                            .any(|f| i.field(f).unwrap_or(0) != 0)
                {
                    return Err(format!("depth-only unsupported {name} modifiers"));
                }
                let mut inputs_bounded = true;
                for operand in i.op().operands.iter().filter(|o| o.input) {
                    let field = operand.field;
                    if operand.format == "NUM_M64" {
                        let pair = field.and_then(|f| i.field(f)).unwrap_or(106);
                        if !conditional
                            || pair > 106
                            || !pair.is_multiple_of(2)
                            || masks & (1 << pair) == 0
                        {
                            return Err("depth-only undefined or nonlocal condition mask".into());
                        }
                        continue;
                    }
                    let field = field.ok_or("depth-only missing operand field")?;
                    let value = i.field(field).ok_or("depth-only missing operand")?;
                    inputs_bounded &= if field == "LITERAL" {
                        bounded_bits(value)
                    } else if value >= 256 || field == "VSRC1" {
                        let reg = value & 255;
                        state.require(reg)?;
                        position |= incoming[reg as usize];
                        bounded[reg as usize]
                    } else if state.scalar(value, false)
                        || value == 107 && state.scalars & (1 << 107) != 0
                        || matches!(value, 240..=248)
                    {
                        inline_depth(i, value)
                    } else {
                        return Err("depth-only undefined or nonlocal scalar input".into());
                    };
                }
                let dst = i.field("VDST").unwrap_or(106) as usize;
                if compare {
                    if dst > 106
                        || pending & (3 << dst) != 0
                        || !dst.is_multiple_of(2)
                        || (dst..=dst + 1).contains(&(users as usize))
                        || matches!(exec, Exec::Saved(s) | Exec::Whole(s) if dst as u32 == s)
                    {
                        return Err(
                            "depth-only compare overwrites saved EXEC or an invalid pair".into(),
                        );
                    }
                    state.scalars &= !(3 << dst);
                    masks |= 1 << dst;
                } else {
                    if dst > 255 || matches!(state.values[dst], Value::First(_)) {
                        return Err("depth-only invalid VGPR or overwritten P1".into());
                    }
                    if name == "V_MAC_F32" {
                        state.require(dst as u32)?;
                        position |= incoming[dst];
                    }
                    incoming[dst] = 0;
                    state.values[dst] = Value::Ready;
                    bounded[dst] =
                        saturate || (conditional || name == "V_MOV_B32") && inputs_bounded;
                    needs_clamp |= saturate;
                }
            }
        }
        normalized.push(*i);
    }
    if exec != Exec::Entry && exec != Exec::Restored {
        return Err("depth-only missing EXEC restore".into());
    }
    let src = export.field("VSRC0").ok_or("missing MRTZ R source")?;
    state.require(src)?;
    if retire {
        if incoming[src as usize] != 1 << 10 || pending != 0 {
            return Err("MRTZ retirement needs unmodified window Z and waited loads".into());
        }
        position |= 1 << 10;
        flags |= 8192 | 16384;
    } else if !bounded[src as usize] {
        return Err("MRTZ R source lacks a defined normal depth in [0,1] or +0".into());
    }
    if state.values.iter().any(|v| matches!(v, Value::First(_))) {
        return Err("depth-only incomplete center interpolation".into());
    }
    Ok((
        normalized,
        flags | if needs_clamp { 8192 } else { 0 },
        position,
    ))
}
