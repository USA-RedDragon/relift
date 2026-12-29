use super::{Inst, prove};
use relift_gpu_amdgpu::cfg::Layout;

/// A decrement followed by a nonzero latch, or a break at one before the
/// decrement. The initializer dominates entry; no edge bypasses the test
/// or writes the counter again within the natural loop.
fn counter(p: &[Inst], layout: &Layout<'_>, end: usize) -> Result<(), String> {
    let err = "pixel loop without a proven counter";
    let head = layout.target(end).ok_or(err)?;
    let init = p.get(head.checked_sub(1).ok_or(err)?).ok_or(err)?;
    if init.name() != "S_MOV_B32" || !(129..=192).contains(&(init.raw[0] & 255)) {
        return Err(err.into());
    }
    let reg = init.field("SDST").ok_or(err)?;
    let step = match p[end].name() {
        "S_CBRANCH_SCC1" if end >= head + 2 && p[end - 1].raw[0] == 0xbf07_8000 | reg => end - 2,
        "S_BRANCH"
            if end >= head + 3
                && p[end - 3].raw[0] == 0xbf06_8100 | reg
                && p[end - 2].name() == "S_CBRANCH_SCC1"
                && layout.target(end - 2) == Some(end + 1) =>
        {
            end - 1
        }
        _ => return Err(err.into()),
    };
    if p[step].raw[0] != 0x8080_8100 | (reg << 16) | reg {
        return Err(err.into());
    }
    for (k, i) in p.iter().enumerate() {
        if (head..=end).contains(&k)
            && k != step
            && i.field("SDST")
                .is_some_and(|d| d == reg || i.name().ends_with("64") && d + 1 == reg)
        {
            return Err(err.into());
        }
        if k != end
            && let Some(to) = layout.target(k)
            && (head..=end).contains(&to)
            && (!(head..end).contains(&k) || to > end - 3 || k >= end - 2)
        {
            return Err(err.into());
        }
    }
    Ok(())
}

pub(in crate::shaders::graphics) fn validate(
    p: &[Inst],
    users: u32,
    colour: u32,
) -> Result<u32, String> {
    let layout = Layout::new(p).ok_or("pixel loop layout")?;
    if let Some((head, end)) = relift_gpu_amdgpu::lower::pixel_retirement(p) {
        let save = p[head - 1].field("SDST").ok_or("pixel loop EXEC save")?;
        if save <= users
            || p[..head].iter().any(|i| i.name() == "EXP")
            || p[end + 2..]
                .iter()
                .filter(|i| i.name() == "S_ENDPGM")
                .count()
                != 1
            || p.last().is_none_or(|i| i.name() != "S_ENDPGM")
        {
            return Err("pixel loop EXEC lifetime".into());
        }
        let mut state = super::State {
            values: [super::Value::Undefined; 256],
            primitive: false,
            uniform_scc: false,
            scalars: 0,
            exported: false,
        };
        let mut flags = 256 | 32768;
        for (k, i) in p.iter().enumerate() {
            if k + 1 == head || k == end || k == end + 1 {
                continue;
            }
            if state.exported && i.name() != "S_ENDPGM" {
                return Err("pixel instruction after DONE".into());
            }
            match i.name() {
                "S_MOV_B32" if i.raw[0] == 0xbefc0300 | users => state.primitive = true,
                "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => flags |= state.interpolate(i)?,
                "V_CMPX_GT_F32" | "V_CMPX_LT_F32" => {
                    state.require(i.raw[0] >> 9 & 255)?;
                    if i.raw[0] & 511 >= 256 {
                        state.require(i.raw[0] & 255)?;
                    }
                }
                "V_ADD_F32" | "V_MUL_F32" | "V_MIN_F32" | "V_MAX_F32" | "V_CVT_PKRTZ_F16_F32" => {
                    state.require(i.raw[0] >> 9 & 255)?;
                    if i.raw[0] & 511 >= 256 {
                        state.require(i.raw[0] & 255)?;
                    }
                    let d = (i.raw[0] >> 17 & 255) as usize;
                    if d < 2 {
                        return Err("pixel loop overwrites I/J".into());
                    }
                    state.values[d] = if i.name() == "V_CVT_PKRTZ_F16_F32" {
                        super::Value::Packed
                    } else {
                        super::Value::Ready
                    };
                }
                "EXP" if colour == 9 && i.raw[0] == 0xf800180f => {
                    for reg in i.raw[1].to_le_bytes() {
                        state.require(u32::from(reg))?;
                    }
                    state.exported = true;
                }
                "S_ENDPGM" if state.exported => (),
                _ => return Err(format!("pixel EXEC loop unsupported {}", i.name())),
            }
        }
        return Ok(flags);
    }
    let mut samples = 0;
    for (k, i) in p.iter().enumerate() {
        if super::super::backward(i) {
            counter(p, &layout, k)?;
        }
        if i.name() == "IMAGE_SAMPLE" {
            samples += 1;
        }
    }
    if samples > 1 || samples == 1 && (users != 12 || colour != 4) {
        return Err("pixel loop texture binding".into());
    }
    let flags = prove(p, users, colour, false)?;
    Ok(flags | if samples == 1 { 32768 | 2 | 16 } else { 0 })
}
