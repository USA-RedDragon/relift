use super::predicates::{Effect, Output};
use super::{Res, stop};
use crate::Inst;
use crate::lower::{ps5_pixel_mix_sources, valu};

/// RDNA 2 §§12.8, 12.12: an FP16 interpolation need only supply the
/// selected half. Index by operand, not VGPR: MIX may reread it as FP32.
pub(super) fn required(i: &Inst, index: usize) -> u8 {
    if let Some(sources) = ps5_pixel_mix_sources(i) {
        sources[index].1
    } else if i.name() == "V_CVT_F32_F16"
        && index == 0
        && (valu::half::convert::compact_expand(i) || valu::half::convert::accepts(i))
    {
        1 << (i.field("OP_SEL").unwrap_or(0) & 1)
    } else {
        3
    }
}

pub(super) fn decode(i: &Inst) -> Res<Option<Effect>> {
    let [w, z, ..] = i.raw;
    let dst = w & 255;
    let reject = || {
        stop(&format!(
            "image half form {} {}",
            i.name(),
            i.encoding().name
        ))
    };
    let op = i.op().opcode;
    let mut preserve = false;
    let mut words = if let Some(effect) = single(i)? {
        return Ok(Some(effect));
    } else if i.name().starts_with("V_FMA_MIX") {
        ps5_pixel_mix_sources(i)
            .ok_or_else(reject)?
            .map(|(r, _)| r)
            .to_vec()
    } else if valu::half::packed_half(i) {
        let count = if op == 14 { 3 } else { 2 };
        if count == 2 && z >> 18 & 511 != 0 {
            return Err(reject());
        }
        [z & 511, z >> 9 & 511, z >> 18 & 511][..count].to_vec()
    } else if valu::half::convert::accepts(i) || i.name() == "V_PACK_B32_F16" {
        let count = if op >= 785 { 2 } else { 1 };
        if (z & 0x07ff_ffff) >> (9 * count) != 0
            || matches!(op, 466 | 467 | 483 | 484 | 786 | 787)
                && (w & 0x8000 != 0 || z >> 27 & 3 != 0)
        {
            return Err(reject());
        }
        preserve = op != 395 && op < 785;
        [z & 511, z >> 9 & 511][..count].to_vec()
    } else if valu::half::accepts(i) || valu::half_round(i) {
        if op < 256 {
            let d = w >> 17 & 255;
            if w & 511 == 255 || z >> 16 != 0 {
                return Err(reject());
            }
            return Ok(Some(Effect {
                words: vec![w & 511, 256 + (w >> 9 & 255), 256 + d],
                mask: None,
                output: Output::Vector(d),
            }));
        }
        let count = match op {
            475..=478 => 1,
            306..=310 | 313 | 314 => 2,
            _ => 3,
        };
        if count < 3 && (z >> (count * 9) & (0x07ff_ffff >> (count * 9)) != 0 || w & 0x7800 != 0) {
            return Err(reject());
        }
        preserve = true;
        [z & 511, z >> 9 & 511, z >> 18 & 511][..count].to_vec()
    } else {
        return Ok(None);
    };
    if words.contains(&255) && i.field("LITERAL").is_none() {
        return Err(reject());
    }
    if preserve {
        words.push(256 + dst);
    }
    Ok(Some(Effect {
        words,
        mask: None,
        output: Output::Vector(dst),
    }))
}

fn single(i: &Inst) -> Res<Option<Effect>> {
    let enc = i.encoding().name;
    let op = i.op().opcode
        + match enc {
            "ENC_VOP1" | "VOP1_INST_LITERAL" => 384,
            "ENC_VOP2" | "VOP2_INST_LITERAL" | "VOP2_VOP_SDWA" => 256,
            "ENC_VOP3" | "VOP3_INST_LITERAL" => 0,
            _ => return Ok(None),
        };
    let (count, acc) = match op {
        417..=420 | 426 => (1, false),
        395 if valu::half::convert::compact_expand(i) => (1, false),
        259..=261 | 264 | 271 | 272 => (2, false),
        287 | 299 => (2, true),
        _ if valu::sampled_float_ternary(i) || valu::Cube::decode(i).is_some() => (3, false),
        288 | 289 | 300 | 301 if enc == "VOP2_INST_LITERAL" => (2, false),
        _ => return Ok(None),
    };
    let [w, z, ..] = i.raw;
    let mut dst = w >> 17 & 255;
    let reject = || stop(&format!("image helper writer {enc} {} modifiers", i.name()));
    let mut words = match enc {
        "ENC_VOP1" | "VOP1_INST_LITERAL" => vec![w & 511],
        "ENC_VOP3" | "VOP3_INST_LITERAL" => {
            let abs = w >> 8 & 7;
            let neg = z >> 29;
            let clamp = w & 0x8000 != 0;
            let scale = z >> 27 & 3;
            if w & 0x7800 != 0
                || (abs | neg) >> count != 0
                || count == 1 && (clamp || z & 0x1fff_fe00 != 0)
                || count == 2 && z >> 18 & 511 != 0
                || count == 2
                    && (clamp || scale != 0)
                    && !valu::sampled_negated_mac(i)
                    && (op != 287 || abs | neg != 0 || scale > 1 || clamp && scale != 0)
            {
                return Err(reject());
            }
            dst = w & 255;
            [z & 511, z >> 9 & 511, z >> 18 & 511][..count].to_vec()
        }
        "VOP2_VOP_SDWA" => {
            if z & 0x4f4f_ff00 != 0x0606_0600 && !valu::sampled_sdwa::modified(i) {
                return Ok(None);
            }
            let source = |r: u32, shift: u32| if z >> shift & 128u32 == 0 { 256 + r } else { r };
            vec![source(z & 255, 16), source(w >> 9 & 255, 24)]
        }
        _ => {
            if matches!(op, 288 | 289 | 300 | 301) && w & 511 == 255 {
                return Err(reject());
            }
            vec![w & 511, 256 + (w >> 9 & 255)]
        }
    };
    if words.contains(&255) && i.field("LITERAL").is_none() {
        return Err(reject());
    }
    if acc {
        words.push(256 + dst);
    }
    Ok(Some(Effect {
        words,
        mask: None,
        output: Output::Vector(dst),
    }))
}
