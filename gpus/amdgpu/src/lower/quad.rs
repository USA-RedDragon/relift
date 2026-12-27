use crate::Inst;

#[derive(Clone, Copy)]
enum Value {
    Undefined,
    First(u32),
    Ready,
}

impl Value {
    fn require(self) -> Result<(), String> {
        match self {
            Self::Undefined => Err("pixel undefined VGPR on incoming edge".into()),
            Self::First(_) => Err("pixel incomplete interpolation".into()),
            Self::Ready => Ok(()),
        }
    }
}

/// RDNA 2 S_WQM_B64, DPP_QUAD_PERM and Vulkan fragment derivative groups.
pub fn prove_quad(program: &[Inst]) -> Result<(), String> {
    let mut values = [Value::Undefined; 256];
    let mut saved = None;
    let mut whole = false;
    let mut restored = false;
    let mut primitive = false;
    let mut broadcast = false;
    let mut exported = false;
    for (k, i) in program.iter().enumerate() {
        let w = i.raw[0];
        match i.name() {
            "S_ENDPGM" if exported && k + 1 == program.len() => return Ok(()),
            _ if exported => return Err("pixel quad instruction after export".into()),
            "S_NOP" if w == 0xbf800000 => (),
            "S_MOV_B32" if w == 0xbefc0304 => primitive = true,
            "S_MOV_B64" if saved.is_none() && w & 0xff80ffff == 0xbe80047e => {
                let pair = w >> 16 & 127;
                if !(6..=104).contains(&pair) || pair & 1 != 0 {
                    return Err("pixel quad EXEC save".into());
                }
                saved = Some(pair);
            }
            "S_WQM_B64" if saved.is_some() && !whole && !restored && w == 0xbefe0a7e => {
                whole = true
            }
            "S_MOV_B64" if whole && w & !255 == 0xbefe0400 && saved == Some(w & 255) => {
                whole = false;
                restored = true;
            }
            "S_MOV_B64" => return Err("pixel quad EXEC restore".into()),
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                if !whole {
                    return Err("pixel inactive quad source".into());
                }
                let d = (w >> 18 & 255) as usize;
                let a = w >> 8 & 255;
                let first = i.name() == "V_INTERP_P1_F32";
                if !primitive || d < 2 || a > 1 || i.field("VSRC") != Some(u32::from(!first)) {
                    return Err("pixel quad center input".into());
                }
                values[d] = if first {
                    Value::First(a)
                } else if matches!(values[d],Value::First(b) if a==b) {
                    Value::Ready
                } else {
                    return Err("pixel quad interpolation provenance".into());
                };
            }
            "V_MOV_B32" | "V_SUB_F32" => {
                if !whole {
                    return Err("pixel inactive quad source".into());
                }
                let d = (w >> 17 & 255) as usize;
                let ctrl = i.raw[1] & !255;
                if d < 2
                    || !matches!(
                        (i.encoding().name, i.name(), ctrl),
                        ("VOP1_VOP_DPP16", "V_MOV_B32", 0xff080000)
                            | ("VOP2_VOP_DPP16", "V_SUB_F32", 0xff085500 | 0xff08aa00)
                    )
                {
                    return Err("pixel quad DPP modifiers".into());
                }
                values[(i.raw[1] & 255) as usize].require()?;
                if i.name() == "V_SUB_F32" {
                    values[(w >> 9 & 255) as usize].require()?;
                }
                values[d] = Value::Ready;
                broadcast = true;
            }
            "EXP" if w == 0xf800180f && broadcast => {
                if !restored {
                    return Err("pixel quad export without EXEC restore".into());
                }
                for v in i.raw[1].to_le_bytes() {
                    values[usize::from(v)].require()?;
                }
                exported = true;
            }
            _ => return Err(format!("pixel quad unsupported {}", i.name())),
        }
    }
    Err("pixel quad missing end".into())
}
