use super::{MaskWidth, Res, stop};
use crate::Inst;

#[derive(Clone, Copy)]
pub(super) enum Output {
    Vector(u32),
    Mask(u32),
    Exec,
}

pub(super) struct Effect {
    pub words: Vec<u32>,
    pub mask: Option<u32>,
    pub output: Output,
}

fn checked_mask(width: MaskWidth, d: u32) -> Res<u32> {
    if width.valid(d) {
        Ok(d)
    } else {
        Err(stop("image invalid predicate pair"))
    }
}

pub(super) fn decode(i: &Inst, width: MaskWidth) -> Res<Option<Effect>> {
    if super::dpp::present(i) {
        return super::dpp::effect(i, width).map(Some);
    }
    let name = i.name();
    let select = name == "V_CNDMASK_B32";
    let exec = name.starts_with("V_CMPX_");
    if !(select || exec || name.starts_with("V_CMP_")) {
        if let Some(effect) = super::half::decode(i)? {
            return Ok(Some(effect));
        }
        return super::words::decode(i);
    }
    let reject = || stop(&format!("image predicate {} {name}", i.encoding().name));
    let ty = name.rsplit('_').next().ok_or_else(reject)?;
    if !select && !matches!(ty, "F16" | "F32" | "I32" | "U32") {
        return Err(reject());
    }
    let float = select || matches!(ty, "F16" | "F32");
    let mods = if !float {
        0
    } else if name.contains("_CLASS_") {
        1
    } else {
        3
    };
    let [w, z, ..] = i.raw;
    let mut preserve = false;
    let mut predicate = 106;
    let mut dst = w >> 17 & 255;
    let words = match i.encoding().name {
        "ENC_VOPC" | "ENC_VOP2" | "VOPC_INST_LITERAL" | "VOP2_INST_LITERAL" => {
            [w & 511, 256 + (w >> 9 & 255)]
        }
        "ENC_VOP3" | "VOP3_INST_LITERAL" => {
            let extra = z >> 18 & 511;
            if (w >> 8 & 255 | z >> 29) & !mods != 0 || z >> 27 & 3 != 0 || !select && extra != 0 {
                return Err(reject());
            }
            dst = w & 255;
            if !exec {
                predicate = checked_mask(width, if select { extra } else { dst })?;
            }
            [z & 511, z >> 9 & 511]
        }
        "VOPC_VOP_SDWA_SDST_ENC" | "VOP2_VOP_SDWA" => {
            let source = |r: u32, shift: u32, bit: u32| {
                let c = z >> shift & 255;
                if c & 64 != 0
                    || c & 7 == 7
                    || c & 48 != 0 && mods & bit == 0
                    || float && c & 8 != 0
                    || ty == "F16" && c & 7 < 4
                {
                    return Err(reject());
                }
                Ok(if c & 128 == 0 { 256 + r } else { r })
            };
            if select {
                if z & 0xe000 != 0 || z >> 8 & 7 == 7 || z >> 11 & 3 == 3 {
                    return Err(reject());
                }
                preserve = z >> 8 & 7 != 6 && z >> 11 & 3 == 2;
            } else if z & 0x8000 != 0 {
                if exec {
                    return Err(reject());
                }
                predicate = checked_mask(width, z >> 8 & 127)?;
            }
            [source(z & 255, 16, 1)?, source(w >> 9 & 255, 24, 2)?]
        }
        _ => return Err(reject()),
    };
    if words.contains(&255) && i.field("LITERAL").is_none() {
        return Err(reject());
    }
    let output = if exec {
        Output::Exec
    } else if select {
        Output::Vector(dst)
    } else {
        Output::Mask(predicate)
    };
    let mut words = words.to_vec();
    if preserve {
        words.push(256 + dst);
    }
    Ok(Some(Effect {
        words,
        mask: select.then_some(predicate),
        output,
    }))
}
