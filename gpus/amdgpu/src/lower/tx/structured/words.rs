use super::predicates::{Effect, Output};
use super::{Res, stop};
use crate::Inst;

pub(super) fn decode(i: &Inst) -> Res<Option<Effect>> {
    let [w, z, ..] = i.raw;
    let enc = i.encoding().name;
    let opcode = i.op().opcode
        + match enc {
            "ENC_VOP3" | "VOP3_INST_LITERAL" => 0,
            "ENC_VOP2" | "VOP2_INST_LITERAL" | "VOP2_VOP_SDWA" => 256,
            "ENC_VOP1" | "VOP1_INST_LITERAL" | "VOP1_VOP_SDWA" => 384,
            _ => return Ok(None),
        };
    let count = match opcode {
        389..=392 | 396 | 397 | 401..=404 | 439..=443 => 1,
        303 | 872..=875 => 2,
        265..=268
        | 273..=276
        | 293..=295
        | 361
        | 362
        | 364
        | 771..=773
        | 775..=782
        | 788
        | 886
        | 895 => 2,
        322
        | 323
        | 333
        | 338
        | 339
        | 341
        | 342
        | 344..=349
        | 369
        | 832
        | 850
        | 851
        | 853
        | 854
        | 856
        | 857
        | 862
        | 877
        | 883
        | 885 => 3,
        278 | 280 | 282..=286 | 867 | 868 => 2,
        328..=330 | 334 | 335 | 376 | 836..=839 | 879 | 881 | 882 => 3,
        _ => return Ok(None),
    };
    let reject = || stop(&format!("image word modifiers {} {enc}", i.name()));
    let mut dst = w >> 17 & 255;
    let mut preserve = false;
    let sources = match enc {
        "ENC_VOP3" | "VOP3_INST_LITERAL" => {
            preserve = matches!(opcode, 771..=788 | 832 | 850..=857 | 862);
            let allowed = if preserve {
                0x4000
            } else if opcode == 293 {
                0x8000
            } else {
                0
            };
            let padding = matches!(opcode, 303 | 872 | 873) && z >> 18 == 128;
            if w & 0xff00 & !allowed != 0 || !padding && z >> (9 * count) != 0 {
                return Err(reject());
            }
            dst = w & 255;
            [z & 511, z >> 9 & 511, z >> 18 & 511]
        }
        "VOP1_VOP_SDWA" | "VOP2_VOP_SDWA" => {
            if opcode == 303 {
                return Err(reject());
            }
            let allowed = if opcode == 293 { 0x2000 } else { 0 };
            if z & 0xe000 & !allowed != 0
                || z >> 8 & 7 == 7
                || z >> 11 & 3 == 3
                || count == 1 && z >> 24 != 0
            {
                return Err(reject());
            }
            let source = |r: u32, c: u32| {
                if c & 0x70 != 0 || c & 7 == 7 {
                    return Err(reject());
                }
                Ok(if c & 128 == 0 { 256 + r } else { r })
            };
            preserve = z >> 8 & 7 != 6 && z >> 11 & 3 == 2;
            [source(z & 255, z >> 16)?, source(w >> 9 & 255, z >> 24)?, 0]
        }
        _ => [w & 511, 256 + (w >> 9 & 255), 0],
    };
    let mut words = sources[..count].to_vec();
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
