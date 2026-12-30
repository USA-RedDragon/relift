use super::super::record_channels;
use super::{Inst, State, Value};

pub(in super::super) fn prove(
    program: &[Inst],
    users: u32,
    declared: u32,
) -> Result<(u32, u32, [u32; 4]), String> {
    let [body @ .., export, end] = program else {
        return Err("mixed center incomplete program".into());
    };
    if users > 32
        || export.raw[0] != 0xf800180f
        || export.name() != "EXP"
        || end.name() != "S_ENDPGM"
    {
        return Err("mixed center ABGR32 export".into());
    }
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    };
    let mut pending = 0u128;
    let mut primitive_live = true;
    let mut flat = 0u32;
    let mut smooth = 0u32;
    let mut channels = [0; 4];
    for i in body {
        let w = i.raw[0];
        match i.name() {
            "S_INST_PREFETCH" | "S_NOP" => (),
            "S_MOV_B32" if w == 0xbefc0300 | users && primitive_live => state.primitive = true,
            "S_LOAD_DWORDX4" | "S_BUFFER_LOAD_DWORD" => {
                let dst = (w >> 6) & 127;
                let n = if i.name() == "S_LOAD_DWORDX4" { 4 } else { 1 };
                if dst + n > 106 {
                    return Err("mixed center scalar destination".into());
                }
                let mask = ((1u128 << n) - 1) << dst;
                state.scalars &= !mask;
                primitive_live &= mask & (1 << users) == 0;
                pending |= mask;
            }
            "S_WAITCNT" if w & 0x3f00 == 0 => {
                state.scalars |= pending;
                pending = 0;
            }
            "S_ADD_I32" | "S_PACK_LL_B32_B16" => {
                let dst = (w >> 16) & 127;
                if dst > 105
                    || pending & (1 << dst) != 0
                    || !state.scalar(w & 255, false)
                    || !state.scalar((w >> 8) & 255, false)
                {
                    return Err("mixed center scalar arithmetic".into());
                }
                state.scalars |= 1 << dst;
                primitive_live &= dst != users;
            }
            "V_MOV_B32" | "V_MUL_F32" | "V_MAC_F32" | "V_MAX_F32" | "V_LSHLREV_B32"
                if matches!(i.encoding().name, "ENC_VOP1" | "ENC_VOP2") =>
            {
                let dst = (w >> 17) & 255;
                if w & 256 != 0 {
                    state.require(w & 255)?;
                } else if !state.scalar(w & 255, false) && !matches!(w & 255, 240..=248) {
                    return Err("mixed center unavailable scalar".into());
                }
                if i.name() != "V_MOV_B32" {
                    state.require((w >> 9) & 255)?;
                }
                if i.name() == "V_MAC_F32" {
                    state.require(dst)?;
                }
                state.values[dst as usize] = Value::Ready;
            }
            "V_INTERP_MOV_F32" | "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                let attr = (w >> 10) & 63;
                let dst = (w >> 18 & 255) as usize;
                if !state.primitive || attr >= declared || i.encoding().name != "ENC_VINTRP" {
                    return Err("mixed center primitive or attribute".into());
                }
                if i.name() == "V_INTERP_MOV_F32" {
                    if i.field("VSRC") != Some(2) || dst < 2 {
                        return Err("mixed center requires flat P0 outside I/J".into());
                    }
                    flat |= 1 << attr;
                    state.values[dst] = Value::Ready;
                } else {
                    smooth |= 1 << attr;
                    state.interpolate_params(i, true, (4 * declared) as u8)?;
                }
                record_channels(&mut channels, attr, 1 << ((w >> 8) & 3));
            }
            name => return Err(format!("mixed center unsupported {name}")),
        }
    }
    if flat & smooth != 0 || flat | smooth != (1 << declared) - 1 {
        return Err("mixed center requires distinct dense attributes".into());
    }
    for reg in export.raw[1].to_le_bytes() {
        state.require(u32::from(reg))?;
    }
    let flags = 256 | 0x20000 | ((declared - 1) << 24) | (declared << 19);
    Ok((
        flags | if channels[0] & 12 != 0 { 128 } else { 0 },
        flat,
        channels,
    ))
}
