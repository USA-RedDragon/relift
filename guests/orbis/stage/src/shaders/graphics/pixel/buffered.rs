use super::{Inst, State, Value};

pub(crate) fn scalar_only(p: &[Inst]) -> bool {
    p.iter().all(|i| {
        let name = i.name();
        matches!(
            name,
            "S_INST_PREFETCH" | "S_NOP" | "S_MOV_B32" | "S_WAITCNT"
        ) || matches!(name, "S_LOAD_DWORDX2" | "S_LOAD_DWORDX4")
            || matches!(name, "V_INTERP_P1_F32" | "V_INTERP_P2_F32")
            || matches!(name, "V_MUL_F32" | "V_MAC_F32" | "V_SUB_F32" | "V_RCP_F32")
            || matches!(name, "V_MAD_F32" | "V_MADAK_F32" | "V_CVT_PKRTZ_F16_F32")
            || matches!(name, "EXP" | "S_ENDPGM")
    })
}

pub(crate) fn prove(
    p: &[Inst],
    users: u32,
    declared: u32,
    inputs: u32,
    colour: u32,
    level_zero: bool,
    mut inline: Option<&mut Vec<[u32; 4]>>,
) -> Result<[u32; 4], String> {
    let array_fetch = inputs == 0x302 && colour == 4;
    let scalar_only = inputs == 2 && declared == 2 && colour == 4 && scalar_only(p);
    let center = inputs == 2 && !level_zero && inline.is_some();
    let mut constants = [None; 108];
    let mut written = 0u128;
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    };
    if inputs == 0x302 {
        state.values[2..4].fill(Value::Ready);
    } else if inputs == 0x402 {
        state.values[2] = Value::Ready;
    }
    let mut saved = None;
    let mut whole = false;
    let mut restored = level_zero || scalar_only;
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
        if vcc
            && whole
            && i.name() == "S_LSHL_B32"
            && dst == 106
            && (128..160).contains(&(w >> 8 & 255))
        {
            vcc = false;
        }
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
            if center && written & mask != 0 {
                return Err("center constant sampler overwritten word".into());
            }
            Ok(mask)
        };
        match i.name() {
            "S_ENDPGM"
                if k + 1 == p.len()
                    && state.exported
                    && (samples > 0 || scalar_only)
                    && vm.is_empty()
                    && pending == 0 =>
            {
                return Ok(channels);
            }
            _ if state.exported => return Err("buffered operation after DONE".into()),
            n if center && !whole && !restored && n.starts_with("V_") => {
                return Err("center constant sampler vector before WQM".into());
            }
            "S_NOP" | "S_INST_PREFETCH" => (),
            "S_MOV_B32" if w == 0xbefc0300 | users && primitive_live => state.primitive = true,
            "S_MOV_B32" if level_zero && dst < 106 => {
                let mask = scalar_range(dst, 1)?;
                let value = super::super::indirect::constant(i, source);
                if value.is_none() && !(source < 106 && state.scalar(source, false)) {
                    return Err("level-zero scalar move source".into());
                }
                constants[dst as usize] = value;
                state.scalars |= mask;
                primitive_live &= dst != users;
            }
            "S_MOV_B32" if colour > 15 && dst < 106 => {
                if !(source < users && state.scalar(source, false)
                    || super::super::indirect::constant(i, source).is_some()
                    || matches!(source, 240..=248))
                {
                    return Err("buffered scalar move source".into());
                }
                let mask = scalar_range(dst, 1)?;
                constants[dst as usize] = None;
                state.scalars |= mask;
                primitive_live &= dst != users;
            }
            "S_BFM_B64" | "S_MOV_B64"
                if !center && !level_zero && inline.is_some() && dst < 106 && source != 126 =>
            {
                if !dst.is_multiple_of(2) {
                    return Err("Z sampler pair alignment".into());
                }
                let immediate =
                    |s| super::super::indirect::constant(i, s).ok_or("Z sampler immediate");
                let value = if i.name() == "S_BFM_B64" {
                    let width = immediate(source)? & 63;
                    ((1u64 << width) - 1) << (immediate(w >> 8 & 255)? & 63)
                } else {
                    let value = immediate(source)?;
                    if value >> 31 != 0 {
                        return Err("Z sampler literal high bit".into());
                    }
                    u64::from(value)
                };
                let mask = scalar_range(dst, 2)?;
                state.scalars &= !mask;
                primitive_live &= mask & (1 << users) == 0;
                constants[dst as usize] = Some(value as u32);
                constants[dst as usize + 1] = Some((value >> 32) as u32);
            }
            "S_MOV_B64" | "S_MOVK_I32" | "S_BFM_B32"
                if level_zero
                    || center && (i.name() != "S_MOV_B64" || dst != 126 && source != 126) =>
            {
                let constant = |s| {
                    super::super::indirect::constant(i, s).ok_or("level-zero sampler immediate")
                };
                let (n, value) = match i.name() {
                    "S_MOVK_I32" => (1, w as i16 as i32 as u32),
                    "S_BFM_B32" => {
                        let width = constant(source)? & 31;
                        (1, ((1u32 << width) - 1) << (constant(w >> 8 & 255)? & 31))
                    }
                    _ if source == 255 && z >> 31 != 0 => {
                        return Err("level-zero sampler literal high bit".into());
                    }
                    _ if source == 255 && i.words() == 2 && dst.is_multiple_of(2) => (2, z),
                    _ => return Err("level-zero sampler pair".into()),
                };
                let mask = scalar_range(dst, n)?;
                if dst + n > 106 {
                    return Err("level-zero sampler register".into());
                }
                state.scalars &= !mask;
                primitive_live &= mask & (1 << users) == 0;
                written |= mask;
                constants[dst as usize] = Some(value);
                if n == 2 {
                    constants[dst as usize + 1] = Some(0);
                }
            }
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
                constants[dst as usize..dst as usize + 2].fill(None);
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
                let first = (w >> 6 & 127) as usize;
                constants[first..first + mask.count_ones() as usize].fill(None);
                pending |= mask;
                state.scalars &= !mask;
                primitive_live &= mask & (1 << users) == 0;
            }
            "S_ADD_I32" if !level_zero => {
                let mask = scalar_range(dst, 1)?;
                if dst >= 106 || !state.scalar(source, false) || !state.scalar(w >> 8 & 255, false)
                {
                    return Err("buffered ADD pending or nonuniform scalar".into());
                }
                constants[dst as usize] = None;
                state.scalars |= mask;
                primitive_live &= mask & (1 << users) == 0;
            }
            "S_LSHL_B32" if !level_zero && source < 108 && state.scalars & (1 << source) != 0 => {
                let mask = scalar_range(dst, 1)?;
                constants[dst as usize] = None;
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
            "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16" if whole => {
                state.half_pair(i, declared)?;
                super::super::record_channels(&mut channels, z & 63, 1 << (z >> 6 & 3));
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" if whole || level_zero || scalar_only => {
                state.interpolate_params(i, true, (4 * declared) as u8)?;
                let attr = (w >> 10) & 63;
                super::super::record_channels(&mut channels, attr, 1 << ((w >> 8) & 3));
            }
            "IMAGE_LOAD" if array_fetch && whole && w == 0xf000_0128 && z >> 21 == 0 => {
                let addr = (z & 255) as usize;
                let dest = (z >> 8 & 255) as usize;
                for (j, max) in [63, 63, 31].into_iter().enumerate() {
                    if !matches!(state.values.get(addr + j), Some(Value::Bounded(bound)) if *bound <= max)
                    {
                        return Err("array fetch unbounded coordinate".into());
                    }
                }
                if state.values[dest] == Value::Pending {
                    return Err("array fetch pending overwrite".into());
                }
                state.values[dest] = Value::Pending;
                vm.push(dest..dest + 1);
            }
            "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ"
                if i.words() == 2
                    && z >> 26 == 0
                    && (whole && w & !0xf01 == 0xf0800008
                        || level_zero && w & !0xf00 == 0xf09c0008) =>
            {
                if let Some(inline) = inline.as_deref_mut() {
                    let start = ((z >> 21 & 31) * 4) as usize;
                    let Some([Some(a), Some(b), Some(c), Some(d)]) =
                        constants.get(start..start + 4)
                    else {
                        if center {
                            return Err("center constant sampler unknown word".into());
                        }
                        return Err("level-zero sampler provenance".into());
                    };
                    inline.push([*a, *b, *c, *d]);
                }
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
                } else if (level_zero || scalar_only) && source == 255
                    || !state.vector_scalar(source, false)
                {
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
            "EXP" if restored && colour > 15 && i.field("COMPR") == Some(0) => {
                state.require(z & 255)?;
                state.exported = i.field("DONE") == Some(1);
            }
            "EXP" if restored && (colour > 15 || w == 0xf8001c0f) => {
                let pairs = if w & 15 == 3 { 1 } else { 2 };
                for r in &z.to_le_bytes()[..pairs] {
                    if state.require(u32::from(*r))? != Value::Packed {
                        return Err("buffered packed output".into());
                    }
                }
                state.exported = i.field("DONE") == Some(1);
            }
            "V_CMP_LT_F32" | "V_CMP_LE_F32" | "V_CMP_GE_F32" | "V_CMP_CLASS_F32"
            | "V_CMP_NEQ_F32"
                if saved == Some(106) || pending & (3 << 106) != 0 =>
            {
                return Err("buffered compare aliases saved EXEC or pending VCC".into());
            }
            "V_EXP_F32" | "V_LOG_F32" | "V_SUBREV_F32" | "V_CVT_PKRTZ_F16_F32" if level_zero => {
                let (dest, a, b) = match (i.name(), i.encoding().name) {
                    ("V_EXP_F32" | "V_LOG_F32", "ENC_VOP1") => ((w >> 17) & 255, w & 511, None),
                    ("V_LOG_F32", "VOP1_VOP_SDWA") if matches!(z >> 8, 0x606 | 0x1606 | 0x2606) => {
                        ((w >> 17) & 255, 256 + (z & 255), None)
                    }
                    ("V_SUBREV_F32", "ENC_VOP2") => {
                        ((w >> 17) & 255, w & 511, Some(256 + (w >> 9 & 255)))
                    }
                    ("V_CVT_PKRTZ_F16_F32", "ENC_VOP3") => (w & 255, z & 511, Some(z >> 9 & 511)),
                    _ => return Err(format!("level-zero vector {} controls", i.name())),
                };
                for src in [Some(a), b].into_iter().flatten() {
                    if src >= 256 {
                        state.require(src - 256)?;
                    } else if src == 255 || !state.scalar(src, false) && !matches!(src, 240..=248) {
                        return Err("level-zero scalar not ready".into());
                    }
                }
                if state.values[dest as usize] == Value::Pending {
                    return Err("level-zero pending vector overwrite".into());
                }
                state.values[dest as usize] = if i.name() == "V_CVT_PKRTZ_F16_F32" {
                    Value::Packed
                } else {
                    Value::Ready
                };
            }
            "V_FMA_MIX_F32" if whole || restored => state.mix(i)?,
            "V_RCP_F32" if level_zero && i.encoding().name != "ENC_VOP1" => {
                return Err("level-zero reciprocal encoding".into());
            }
            n if level_zero && (n.starts_with("V_CMP") || n == "V_CNDMASK_B32") => {
                return Err("level-zero mask dataflow".into());
            }
            "V_MADMK_F32" if level_zero => array_vector(&mut state, i)?,
            "V_CVT_I32_F32" | "V_AND_B32" | "V_MADMK_F32" | "V_SQRT_F32" | "V_BFI_B32"
                if array_fetch && whole =>
            {
                array_vector(&mut state, i)?;
            }
            n if array_fetch && (n.starts_with("V_CMP") || n == "V_CNDMASK_B32") => {
                return Err("array fetch mask dataflow".into());
            }
            n if n.starts_with("V_") => {
                state.vector(i, &mut vcc, !center && !level_zero && inline.is_some())?
            }
            n => return Err(format!("buffered pixel {n}")),
        }
    }
    Err("buffered missing end".into())
}

pub(crate) fn packed_inputs(p: &[Inst]) -> Result<u32, String> {
    let mut packed = 0;
    for i in p
        .iter()
        .filter(|i| matches!(i.name(), "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16"))
    {
        let z = i.raw[1];
        let attr = z & 63;
        if !(2..8).contains(&attr) {
            return Err("FP16 interpolation requires a dense extra PARAM".into());
        }
        packed |= 1 << (2 * attr + (z >> 8 & 1));
    }
    if packed != 0
        && p.iter().any(|i| {
            i.encoding().name == "ENC_VINTRP"
                && (i.raw[0] >> 10 & 63) < 8
                && packed >> (2 * (i.raw[0] >> 10 & 63)) & 3 != 0
        })
    {
        return Err("mixed FP16/FP32 parameter linkage".into());
    }
    Ok(packed)
}

impl State {
    fn half_pair(&mut self, i: &Inst, declared: u32) -> Result<(), String> {
        let [w, z, ..] = i.raw;
        let d = (w & 255) as usize;
        let key = (z & 511) as u16;
        let second = i.name() == "V_INTERP_P2_F16";
        let src = z >> 18 & 511;
        if i.encoding().name != "ENC_VOP3"
            || z >> 27 != 0
            || w & 0xbf00 != 0
            || z & 63 >= declared
            || z >> 9 & 511 != 256 + u32::from(second)
            || if second {
                src < 256
            } else {
                src != 0 || w & 0x4000 != 0
            }
        {
            return Err("FP16 interpolation operands".into());
        }
        if !self.primitive || self.values[usize::from(second)] != Value::Undefined {
            return Err("FP16 primitive mask or overwritten center".into());
        }
        let old = self.values[d];
        if old == Value::Pending {
            return Err("FP16 interpolation pending destination".into());
        }
        self.values[d] = if second {
            if self.values[(src - 256) as usize] != Value::FirstHalf(key) {
                return Err("FP16 P2 requires matching P1LL attribute, channel and half".into());
            }
            let previous = match old {
                Value::Undefined => 0,
                Value::PartialHalf(mask) => mask,
                Value::First(_) => {
                    return Err("FP16 overwrite of incomplete FP32 interpolation".into());
                }
                _ => 3,
            };
            match previous | (1 << (w >> 14 & 1)) {
                3 => Value::Ready,
                mask => Value::PartialHalf(mask),
            }
        } else {
            Value::FirstHalf(key)
        };
        Ok(())
    }
}

fn array_vector(state: &mut State, i: &Inst) -> Result<(), String> {
    let [w, z, ..] = i.raw;
    let dst = (w >> 17 & 255) as usize;
    let src = w & 511;
    let (dest, value) = match (i.name(), i.encoding().name) {
        ("V_CVT_I32_F32" | "V_SQRT_F32", "ENC_VOP1") => {
            if src >= 256 {
                state.require(src - 256)?;
            } else if i.name() != "V_CVT_I32_F32" || src > 107 || state.scalars & (1 << src) == 0 {
                return Err("array fetch unavailable coordinate".into());
            }
            (dst, Value::Ready)
        }
        ("V_AND_B32", "ENC_VOP2") if (128..=192).contains(&src) => {
            state.require(w >> 9 & 255)?;
            (dst, Value::Bounded((src - 128) as u8))
        }
        ("V_MADMK_F32", "VOP2_INST_LITERAL") if src >= 256 => {
            state.require(src - 256)?;
            state.require(w >> 9 & 255)?;
            (dst, Value::Ready)
        }
        ("V_BFI_B32", "VOP3_INST_LITERAL")
            if z & 511 == 255 && (240..=248).contains(&(z >> 9 & 511)) && z & (1 << 26) != 0 =>
        {
            state.require(z >> 18 & 255)?;
            ((w & 255) as usize, Value::Ready)
        }
        _ => return Err(format!("array fetch {} controls", i.name())),
    };
    if state.values[dest] == Value::Pending {
        return Err("array fetch vector overwrites pending sample".into());
    }
    state.values[dest] = value;
    Ok(())
}
