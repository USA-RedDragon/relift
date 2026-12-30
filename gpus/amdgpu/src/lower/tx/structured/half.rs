use super::predicates::{Effect, Output};
use super::{Res, stop};
use crate::Inst;
use crate::lower::{ps5_pixel_mix_sources, valu};

pub(super) fn decode(i: &Inst) -> Res<Option<Effect>> {
    let [w, z, ..] = i.raw;
    let dst = w & 255;
    let reject = || stop(&format!("image half form {} {}", i.name(), i.encoding().name));
    let op = i.op().opcode;
    let mut preserve = false;
    let mut words = if i.name().starts_with("V_FMA_MIX") {
        ps5_pixel_mix_sources(i).ok_or_else(reject)?.map(|(r, _)| r).to_vec()
    } else if valu::half::packed_half(i) {
        let count = if op == 14 { 3 } else { 2 };
        if count == 2 && z >> 18 & 511 != 0 {
            return Err(reject());
        }
        [z & 511, z >> 9 & 511, z >> 18 & 511][..count].to_vec()
    } else if valu::half::convert::accepts(i) || i.name() == "V_PACK_B32_F16" {
        let count = if op >= 785 { 2 } else { 1 };
        if (z & 0x07ff_ffff) >> (9 * count) != 0
            || matches!(op, 466 | 467 | 483 | 484 | 786 | 787) && (w & 0x8000 != 0 || z >> 27 & 3 != 0)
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
    Ok(Some(Effect { words, mask: None, output: Output::Vector(dst) }))
}
