//! A single mip with identical MIN/MAG filters, anisotropy off and
//! no LOD queries makes the implicit derivatives unobservable. Prove the
//! WQM region is lane-local, reads only one texture and saves/restores
//! EXEC around the sample. Each covered invocation then computes just its
//! own values. Vulkan helper invocations cannot commit exports or atomics.

use super::tx::{Res, unsupported};
use super::{LowerError, Options, tx};
use crate::Inst;

/// RDNA 2 ISA pp. 29, 217; Mesa ACO insert_waitcnt: VM_CNT retires in issue order.
pub fn prove_size(p: &[Inst]) -> Result<bool, String> {
    let Some(k) = p.iter().position(|i| i.name() == "IMAGE_GET_RESINFO") else {
        return Ok(false);
    };
    let order = "pixel size operation order";
    let Some(start) = k.checked_sub(1) else {
        return Err(order.into());
    };
    let Some([mov, query, scalar_wait, sample, wait, x, y, done]) = p.get(start..start + 8) else {
        return Err(order.into());
    };
    if sample.name() != "IMAGE_SAMPLE"
        || sample.words() != 2
        || sample.raw[0] & !1 != 0xf0800108
        || sample.raw[1] >> 16 != 0x40
        || scalar_wait.raw[0] != 0xbf8cc07f
        || p.iter().filter(|i| i.name().starts_with("IMAGE_")).count() != 2
    {
        return Err(order.into());
    }
    if start < 3
        || !matches!(p[0].name(), "V_MOV_B32" | "S_NOP")
        || p[1].name() != "S_CMP_LG_U32"
        || p[2].name() != "S_CBRANCH_SCC0"
        || p[2].raw[0] & 65535
            != p[3..start + 8]
                .iter()
                .map(|i| i.words() as u32)
                .sum::<u32>()
        || !p[3..start].iter().all(|i| {
            matches!(
                i.name(),
                "S_MOV_B32" | "S_NOP" | "V_INTERP_P1_F32" | "V_INTERP_P2_F32"
            )
        })
        || !p[start + 8..]
            .iter()
            .all(|i| matches!(i.name(), "V_CVT_PKRTZ_F16_F32" | "EXP" | "S_ENDPGM"))
    {
        return Err(order.into());
    }
    if query.words() != 2 || query.raw[0] != 0xf0380308 || query.raw[1] >> 16 != 0 {
        return Err("pixel size controls".into());
    }
    let d = query.raw[1] >> 8 & 255;
    if !(2..=254).contains(&d) {
        return Err("pixel size destination".into());
    }
    if query.raw[1] & 255 != d || mov.raw[0] != (0x7e000280 | d << 17) {
        return Err("pixel size LOD".into());
    }
    let a = sample.raw[1] & 255;
    let t = sample.raw[1] >> 8 & 255;
    if (d..=d + 1).contains(&t) || a <= d + 1 && d <= a + 1 {
        return Err("pixel size sample alias".into());
    }
    if !matches!(wait.raw[0], 0xbf8c3f70 | 0xbf8c3f71) || done.raw[0] != 0xbf8c3f70 {
        return Err("pixel size wait".into());
    }
    for (n, i) in [(d, x), (d + 1, y)] {
        let dst = i.raw[0] >> 17 & 255;
        if i.raw[0] != (0x7e000b00 | dst << 17 | n)
            || dst < 2
            || dst == t
            || (n == d && dst == d + 1)
        {
            return Err("pixel size signed conversion".into());
        }
    }
    Ok(true)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Value {
    Unknown,
    Position,
    Slice,
    Coordinate,
    Bias,
    PackedCoordinate,
    PackedSlice,
    Texel,
    Packed,
}

pub(super) fn lower(p: &[Inst], o: &Options, guard: Option<[Inst; 2]>) -> Res<Vec<u32>> {
    use Value::*;
    let packed = o.combined_sampler && p.iter().any(|i| crate::ps5::sample_160_a16(&i.raw));
    let volume = o.combined_sampler
        && p.iter()
            .any(|i| i.name() == "IMAGE_SAMPLE" && i.field("DIM") == Some(2));
    let array = o.combined_sampler
        && p.iter()
            .any(|i| i.name() == "IMAGE_SAMPLE" && i.field("DIM") == Some(5));
    let biased = o.combined_sampler
        && p.iter()
            .any(|i| i.op().opcode == 165 && i.name() == "IMAGE_SAMPLE_B");
    if o.color_format != 4
        || !(12..=32).contains(&o.user_sgprs)
        || o.float_mode & 0xb3 != 0x80
        || o.ieee
    {
        return Err(LowerError::Unsupported(
            "point texture launch or float mode".into(),
        ));
    }
    let mut values = [Unknown; 256];
    values[2..4].fill(Position);
    let mut saved = None;
    let mut whole = false;
    let mut sampled = false;
    let mut partial = false;
    let mut ready = false;
    let mut restored = false;
    let mut export = false;
    let mut body = Vec::new();
    for (index, i) in p.iter().enumerate() {
        let word = i.raw[0];
        let d = (word >> 17 & 255) as usize;
        let a = (word & 511) as usize;
        let b = (word >> 9 & 255) as usize;
        match i.name() {
            "S_MOV_B64"
                if !whole && !restored && saved.is_none() && word & 0xff80_ffff == 0xbe80_047e =>
            {
                let pair = word >> 16 & 127;
                if pair < o.user_sgprs || pair > 106 || pair & 1 != 0 {
                    return unsupported(i, "point texture EXEC save");
                }
                saved = Some(pair);
            }
            "S_WQM_B64" if word == 0xbefe_0a7e && saved.is_some() && !whole && !restored => {
                whole = true
            }
            "S_MOV_B64"
                if whole && sampled && word & !255 == 0xbefe_0400 && saved == Some(word & 255) =>
            {
                whole = false;
                restored = true;
            }
            "V_MUL_F32"
                if whole
                    && !sampled
                    && i.words() == 1
                    && (12..o.user_sgprs).contains(&(a as u32))
                    && values[b] == Position =>
            {
                values[d] = Coordinate;
                body.push(*i);
            }
            "V_MOV_B32"
                if (volume || array)
                    && (!packed || whole)
                    && !sampled
                    && word & 0xfe01_fe00 == 0x7e00_0200
                    && (12..o.user_sgprs).contains(&(a as u32)) =>
            {
                values[d] = Slice;
                body.push(*i);
            }
            "V_MOV_B32"
                if biased
                    && whole
                    && !sampled
                    && word & 0xfe01_fe00 == 0x7e00_0200
                    && ((12..o.user_sgprs).contains(&(a as u32))
                        || matches!(a, 128 | 240..=248 | 255)) =>
            {
                values[d] = Bias;
                body.push(*i);
            }
            "IMAGE_SAMPLE_B"
                if biased
                    && whole
                    && !sampled
                    && i.op().opcode == 165
                    && crate::ps5::sample_165(&i.raw)
                    && i.raw[1] >> 16 == 0x40 =>
            {
                let addr = (i.raw[1] & 255) as usize;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                let channels = (word >> 8 & 15).count_ones() as usize;
                let u = i.field("VADDRA").map_or(addr + 1, |r| r as usize);
                let v = i.field("VADDRB").map_or(addr + 2, |r| r as usize);
                if dst + channels > values.len()
                    || !matches!(values[addr], Bias | Coordinate)
                    || values.get(u) != Some(&Coordinate)
                    || values.get(v) != Some(&Coordinate)
                {
                    return unsupported(i, "point texture bias or coordinates");
                }
                values[dst..dst + channels].fill(Texel);
                partial = channels < 4;
                sampled = true;
                body.push(*i);
            }
            "V_CVT_PKRTZ_F16_F32"
                if packed && whole && !sampled && i.encoding().name == "ENC_VOP2" && a >= 256 =>
            {
                values[d] = match (values[a - 256], values[b]) {
                    (Coordinate, Coordinate) => PackedCoordinate,
                    (Slice, Slice | Coordinate) if array => PackedSlice,
                    _ => return unsupported(i, "point texture packed coordinate sources"),
                };
                body.push(*i);
            }
            "IMAGE_SAMPLE"
                if whole
                    && !sampled
                    && i.raw[1] >> 16 == if packed { 0x4040 } else { 0x40 }
                    && if packed {
                        crate::ps5::sample_160_a16(&i.raw)
                    } else if volume {
                        word == 0xf080_0f10
                    } else if array {
                        (word & !0xf01 == 0xf080_0028 && word & 0xf00 != 0)
                            || (word == 0xf080_0a2a && i.raw[2] <= 0xffff)
                            || crate::ps5::sample_160_nsa_array(&i.raw)
                    } else {
                        word & 0xf00 != 0
                            && match word & !0xf01 {
                                0xf080_0008 => true,
                                0xf080_000a => i.raw[2] <= 255,
                                _ => false,
                            }
                    } =>
            {
                let addr = (i.raw[1] & 255) as usize;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                let channels = (word >> 8 & 15).count_ones() as usize;
                let defined = if packed {
                    values[addr] == PackedCoordinate
                        && (!array
                            || values.get(i.field("VADDRA").map_or(addr + 1, |r| r as usize))
                                == Some(&PackedSlice))
                } else {
                    values[addr] == Coordinate
                        && values.get(i.field("VADDRA").map_or(addr + 1, |y| y as usize))
                            == Some(&Coordinate)
                        && (!(volume || array)
                            || values.get(i.field("VADDRB").map_or(addr + 2, |z| z as usize))
                                == Some(&Slice))
                };
                if dst + channels > values.len() || !defined {
                    return unsupported(i, "point texture coordinates");
                }
                values[dst..dst + channels].fill(Texel);
                partial = channels < 4;
                sampled = true;
                body.push(*i);
            }
            "S_WAITCNT" if sampled && !export && word & 0xc00f == 0 => ready = true,
            "V_CVT_PKRTZ_F16_F32"
                if ready
                    && !export
                    && i.words() == 1
                    && a >= 256
                    && [values[a - 256], values[b]]
                        .into_iter()
                        .all(|v| v == Texel || (partial && v == Coordinate)) =>
            {
                values[d] = Packed;
                body.push(*i);
            }
            "EXP"
                if restored
                    && !export
                    && word == 0xf800_1c0f
                    && i.raw[1].to_le_bytes()[..2]
                        .iter()
                        .all(|&s| values[s as usize] == Packed) =>
            {
                export = true;
                body.push(*i);
            }
            "S_ENDPGM" if export && index + 1 == p.len() => {
                body.push(*i);
                if let Some([cmp, mut branch]) = guard {
                    let skip = body.iter().map(Inst::words).sum::<usize>() - 1;
                    if skip > 32767 {
                        return unsupported(&branch, "indirect guard span");
                    }
                    branch.raw[0] = (branch.raw[0] & !0xffff) | skip as u32;
                    body.splice(..0, [cmp, branch]);
                }
                return tx::lower_point(&body, o);
            }
            _ => return unsupported(i, "point texture data flow or EXEC"),
        }
    }
    Err(LowerError::Unsupported(
        "missing point texture export".into(),
    ))
}
