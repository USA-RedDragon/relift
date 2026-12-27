//! A single mip with identical MIN/MAG filters, anisotropy off and
//! no LOD queries makes the implicit derivatives unobservable. Prove the
//! WQM region is lane-local, reads only one texture and saves/restores
//! EXEC around the sample. Each covered invocation then computes just its
//! own values. Vulkan helper invocations cannot commit exports or atomics.

use super::tx::{Res, unsupported};
use super::{LowerError, Options, tx};
use crate::Inst;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Value {
    Unknown,
    Position,
    Slice,
    Coordinate,
    Texel,
    Packed,
}

pub(super) fn lower(p: &[Inst], o: &Options, guard: Option<[Inst; 2]>) -> Res<Vec<u32>> {
    use Value::*;
    let volume = o.combined_sampler
        && p.iter()
            .any(|i| i.name() == "IMAGE_SAMPLE" && i.field("DIM") == Some(2));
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
    let mut red_only = false;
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
                if volume
                    && !sampled
                    && word & 0xfe01_fe00 == 0x7e00_0200
                    && (12..o.user_sgprs).contains(&(a as u32)) =>
            {
                values[d] = Slice;
                body.push(*i);
            }
            "IMAGE_SAMPLE"
                if whole
                    && !sampled
                    && if volume {
                        word == 0xf080_0f10
                    } else {
                        matches!(word & !1, 0xf080_0108 | 0xf080_0f08)
                    }
                    && i.raw[1] >> 16 == 0x40
                    && i.words() == 2 =>
            {
                let addr = (i.raw[1] & 255) as usize;
                let dst = (i.raw[1] >> 8 & 255) as usize;
                let channels = (word >> 8 & 15).count_ones() as usize;
                if dst + channels > values.len()
                    || addr > 254
                    || values[addr..addr + 2] != [Coordinate; 2]
                    || volume && values.get(addr + 2) != Some(&Slice)
                {
                    return unsupported(i, "point texture coordinates");
                }
                values[dst..dst + channels].fill(Texel);
                red_only = channels == 1;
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
                        .all(|v| v == Texel || (red_only && v == Coordinate)) =>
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
