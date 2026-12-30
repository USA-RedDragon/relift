use super::{Inst, State, Value};

pub(crate) fn prove(p: &[Inst], users: u32, declared: u32) -> Result<[u32; 4], String> {
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    };
    let mut saved = None;
    let mut whole = false;
    let mut restored = false;
    let mut channels = [0; 4];
    let mut vcc = false;
    let mut pending = 0u128;
    let mut primitive_live = true;
    let mut samples = 0;
    let mut vm: Vec<std::ops::Range<usize>> = Vec::new();
    for (k, i) in p.iter().enumerate() {
        let [w, z, ..] = i.raw;
        let dst = (w >> 16) & 127;
        let source = w & 255;
        let scalar_range = |dst: u32, n: u32| -> Result<u128, String> {
            if dst + n > 108 {
                return Err("buffered scalar destination".into());
            }
            let mask = ((1u128 << n) - 1) << dst;
            if mask & pending != 0
                || vcc && mask & (3 << 106) != 0
                || saved.is_some_and(|s: u32| mask & (3u128 << s) != 0)
            {
                return Err("buffered saved EXEC or pending overwrite".into());
            }
            Ok(mask)
        };
        match i.name() {
            "S_ENDPGM"
                if k + 1 == p.len()
                    && state.exported
                    && samples > 0
                    && vm.is_empty()
                    && pending == 0 =>
            {
                return Ok(channels);
            }
            _ if state.exported => return Err("buffered operation after DONE".into()),
            "S_NOP" | "S_INST_PREFETCH" => (),
            "S_MOV_B32" if w == 0xbefc0300 | users && primitive_live => state.primitive = true,
            "S_MOV_B64"
                if w & 0xff80ffff == 0xbe80047e
                    && saved.is_none()
                    && !restored
                    && dst <= 106
                    && dst.is_multiple_of(2) =>
            {
                let mask = scalar_range(dst, 2)?;
                state.scalars &= !mask;
                primitive_live &= mask & (1 << users) == 0;
                saved = Some(dst);
            }
            "S_WQM_B64" if w == 0xbefe0a7e && saved.is_some() && !whole => {
                vcc = false;
                whole = true;
            }
            "S_MOV_B64" if w & !255 == 0xbefe0400 && whole && saved == Some(source) => {
                whole = false;
                restored = true;
                saved = None;
            }
            n if n.starts_with("S_LOAD_DWORD") || n.starts_with("S_BUFFER_LOAD_DWORD") => {
                let mask = scalar_range(w >> 6 & 127, 1 << ((w >> 18) & 7))?;
                pending |= mask;
                state.scalars &= !mask;
                primitive_live &= mask & (1 << users) == 0;
            }
            "S_LSHL_B32" if source < 108 && state.scalars & (1 << source) != 0 => {
                let mask = scalar_range(dst, 1)?;
                state.scalars |= mask;
                primitive_live &= mask & (1 << users) == 0;
            }
            "S_WAITCNT" => {
                if w & 0x3f00 == 0 {
                    state.scalars |= pending;
                    pending = 0;
                }
                let count = ((w & 15) | ((w >> 10) & 48)) as usize;
                let ready = vm.len().saturating_sub(count);
                for span in vm.drain(..ready) {
                    state.values[span].fill(Value::Ready);
                }
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" if whole => {
                state.interpolate_params(i, true, (4 * declared) as u8)?;
                let attr = (w >> 10) & 63;
                super::super::record_channels(&mut channels, attr, 1 << ((w >> 8) & 3));
            }
            "IMAGE_SAMPLE"
                if whole && i.words() == 2 && w & !0xf01 == 0xf0800008 && z >> 26 == 0 =>
            {
                let xy = z & 255;
                let first = (z >> 8 & 255) as usize;
                let n = (w >> 8 & 15).count_ones() as usize;
                if xy == 255
                    || n == 0
                    || first + n > 256
                    || state.values[first..first + n].contains(&Value::Pending)
                {
                    return Err("buffered sample range".into());
                }
                state.require(xy)?;
                state.require(xy + 1)?;
                state.values[first..first + n].fill(Value::Pending);
                vm.push(first..first + n);
                samples += 1;
            }
            "V_CVT_PKRTZ_F16_F32" | "V_MUL_F32" | "V_ADD_F32" | "V_SUB_F32" | "V_MAC_F32"
                if i.encoding().name == "ENC_VOP2" && (whole || restored) =>
            {
                let dest = (w >> 17) & 255;
                if w & 256 != 0 {
                    state.require(source)?;
                } else if !state.scalar(source, false) && !matches!(source, 240..=248) {
                    return Err("buffered scalar not ready".into());
                }
                state.require((w >> 9) & 255)?;
                if i.name() == "V_MAC_F32" {
                    state.require(dest)?;
                }
                if state.values[dest as usize] == Value::Pending {
                    return Err("buffered pending vector overwrite".into());
                }
                state.values[dest as usize] = if i.name() == "V_CVT_PKRTZ_F16_F32" {
                    Value::Packed
                } else {
                    Value::Ready
                };
            }
            "EXP" if restored && w == 0xf8001c0f => {
                for r in &z.to_le_bytes()[..2] {
                    if state.require(u32::from(*r))? != Value::Packed {
                        return Err("buffered packed output".into());
                    }
                }
                state.exported = true;
            }
            "V_CMP_LT_F32" | "V_CMP_LE_F32" if saved == Some(106) || pending & (3 << 106) != 0 => {
                return Err("buffered compare aliases saved EXEC or pending VCC".into());
            }
            n if n.starts_with("V_") => state.vector(i, &mut vcc)?,
            n => return Err(format!("buffered pixel {n}")),
        }
    }
    Err("buffered missing end".into())
}
