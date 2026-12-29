use super::{Inst, State, Value};
use std::fmt::{Display, Formatter};

#[derive(Clone, Copy, Eq, Ord, PartialEq, PartialOrd)]
pub(crate) struct Path {
    pair: u32,
    first: u32,
    second: u32,
}

impl Display for Path {
    fn fmt(&self, f: &mut Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            ", .multiplier = {{ {}, {}, {} }}",
            self.pair, self.first, self.second
        )
    }
}

fn load(i: &Inst, opcode: u32, width: u32) -> Result<(u32, u32, u32), String> {
    let [word, extra, ..] = i.raw;
    let d = word >> 6 & 127;
    if word & !0x1fff != opcode
        || extra & 0xfff00003 != 0xfa000000
        || !d.is_multiple_of(width)
        || (d + width > 106 && (width, d) != (2, 106))
    {
        return Err("PS multiplier load form".into());
    }
    Ok(((word & 63) * 2, extra & 0xfffff, d))
}

pub(crate) fn prove(program: &[Inst], users: u32) -> Result<(Path, Vec<Inst>), String> {
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: 0,
        exported: false,
    };
    let mut path = Path {
        pair: 0,
        first: 0,
        second: 0,
    };
    let mut phase = 0;
    let mut pointer = 0;
    let mut quad = 0;
    let mut products = [None; 256];
    let mut pairs = [None; 256];
    let mut input = 0u8;
    let mut uniform = 0u8;
    let mut packs = 0;
    let mut body = Vec::new();
    let [ops @ .., export, end] = program else {
        return Err("PS multiplier termination".into());
    };
    for mut i in ops.iter().copied() {
        let w = i.raw[0];
        let dst = (w >> 17 & 255) as usize;
        match i.name() {
            "S_INST_PREFETCH" | "S_NOP" => continue,
            "S_MOV_B32" if !state.primitive && w == 0xbefc0300 | users => {
                if (phase >= 1 && (pointer..pointer + 2).contains(&users))
                    || (phase >= 3 && (quad..quad + 4).contains(&users))
                {
                    return Err("PS multiplier clobbered primitive mask".into());
                }
                state.primitive = true;
                i.raw[0] = 0xbefc0304;
            }
            "S_LOAD_DWORDX2" if phase == 0 => {
                (path.pair, path.first, pointer) = load(&i, 0xf4040000, 2)?;
                if path.pair + 2 > users {
                    return Err("PS multiplier outside user pairs".into());
                }
                phase = 1;
                continue;
            }
            "S_LOAD_DWORDX4" if phase == 2 => {
                let root;
                (root, path.second, quad) = load(&i, 0xf4080000, 4)?;
                if root != pointer {
                    return Err("PS multiplier pointer provenance".into());
                }
                phase = 3;
                continue;
            }
            "S_WAITCNT" if matches!(phase, 1 | 3) && matches!(w, 0xbf8cc07f | 0xbf8c0000) => {
                phase += 1;
                continue;
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                if i.name() == "V_INTERP_P2_F32" && state.values[1] != Value::Undefined {
                    return Err("pixel interpolation reads overwritten J".into());
                }
                state.interpolate_center(&i, true)?;
                let d = (w >> 18 & 255) as usize;
                products[d] = None;
                pairs[d] = None;
            }
            "V_MUL_F32" if phase == 4 && i.encoding().name == "ENC_VOP2" => {
                let src = w & 511;
                let Value::Center(c) = state.require(w >> 9 & 255)? else {
                    return Err("PS multiplier expected center value".into());
                };
                if !(quad..quad + 4).contains(&src)
                    || input & (1 << c) != 0
                    || uniform & (1 << (src - quad)) != 0
                {
                    return Err("PS multiplier channel provenance".into());
                }
                input |= 1 << c;
                uniform |= 1 << (src - quad);
                i.raw[0] = w & !511 | (src - quad);
                products[dst] = Some(1u8 << c);
                pairs[dst] = None;
                state.values[dst] = Value::Ready;
            }
            "V_CVT_PKRTZ_F16_F32" if i.encoding().name == "ENC_VOP2" && w & 256 != 0 => {
                let a = products[(w & 255) as usize].ok_or("PS multiplier first product")?;
                let b = products[(w >> 9 & 255) as usize].ok_or("PS multiplier second product")?;
                pairs[dst] = Some(a | b);
                products[dst] = None;
                state.values[dst] = Value::Packed;
                packs += 1;
            }
            _ => return Err(format!("PS multiplier unexpected {}", i.name())),
        }
        body.push(i);
    }
    let [a, b, ..] = export.raw[1].to_le_bytes();
    if phase != 4
        || packs != 2
        || end.name() != "S_ENDPGM"
        || export.name() != "EXP"
        || export.raw[0] != 0xf8001c0f
        || pairs[a as usize].unwrap_or(0) | pairs[b as usize].unwrap_or(0) != 15
    {
        return Err("PS multiplier packed output provenance".into());
    }
    body.extend([*export, *end]);
    Ok((path, body))
}
