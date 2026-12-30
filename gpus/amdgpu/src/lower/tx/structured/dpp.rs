use super::predicates::{self, Effect, Output};
use super::{MaskWidth, Res, Tx, images, op, stop};
use crate::{Decode, Inst, Isa};

#[cfg(test)]
mod tests;

/// AMD RDNA 2 ISA (70648), Data Parallel Primitives. Only whole-quad
/// execution reaches this path: each selected source is active and in range,
/// independent of FI and BOUND_CTRL. A wave row or bank is not a pixel ID.
struct Shuffle {
    plain: Inst,
    control: u32,
    modifiers: [u32; 2],
    disabled: bool,
}

pub(super) fn present(i: &Inst) -> bool {
    i.encoding().name.contains("DPP")
}

fn quad8(bits: u32) -> Res<u32> {
    let src = |n: u32| bits >> (8 + 3 * n) & 7;
    if (0..8).any(|n| src(n) / 4 != n / 4) {
        return Err(stop("DPP8 cross-quad source"));
    }
    if (0..4).any(|n| src(n + 4) != src(n) + 4) {
        return Err(stop("DPP8 wave quad parity"));
    }
    Ok((0..4).fold(0, |map, n| map | (src(n) << (2 * n))))
}

fn quad16(bits: u32) -> Res<u32> {
    if bits & (1 << 17) != 0 {
        return Err(stop("DPP16 reserved bit"));
    }
    match bits >> 8 & 511 {
        map @ 0..=255 => Ok(map),
        0x101..=0x10f | 0x111..=0x11f => Err(stop("DPP16 row shift")),
        0x121..=0x12f => Err(stop("DPP16 row rotate")),
        0x140 | 0x141 => Err(stop("DPP16 row mirror")),
        0x142 | 0x143 | 0x150..=0x15f => Err(stop("DPP16 row broadcast")),
        0x160..=0x16f => Err(stop("DPP16 row xmask")),
        _ => Err(stop("DPP16 reserved control")),
    }
}

fn ordinary(i: &Inst, a: u32, b: Option<u32>) -> Res<Inst> {
    let mut w = (i.raw[0] & !511) | 256 | a;
    if let Some(src) = b {
        w = (w & !(255 << 9)) | (src << 9);
    }
    Isa::Ps5
        .decode(&[w])
        .ok()
        .filter(|p| p.name() == i.name() && matches!(p.encoding().name, "ENC_VOP1" | "ENC_VOP2"))
        .ok_or_else(|| stop("DPP ordinary ALU encoding"))
}

fn decode(i: &Inst, width: MaskWidth) -> Res<Shuffle> {
    let bits = i.raw[1];
    let (control, modifiers, disabled) = match i.encoding().name {
        "VOP1_VOP_DPP8" | "VOP2_VOP_DPP8" => (quad8(bits)?, [0; 2], false),
        "VOP1_VOP_DPP16" | "VOP2_VOP_DPP16" => {
            let control = quad16(bits)?;
            let rows = if width.bits == 3 { 15 } else { 3 };
            let enabled = bits >> 28 & rows;
            let banks = bits >> 24 & 15;
            let disabled = enabled == 0 || banks == 0;
            if !disabled && enabled != rows {
                return Err(stop("DPP16 wave row mask"));
            }
            if !disabled && banks != 15 {
                return Err(stop("DPP16 wave bank mask"));
            }
            (control, [bits >> 20 & 3, bits >> 22 & 3], disabled)
        }
        _ => return Err(stop("DPP encoding")),
    };
    if i.name().contains("MOVREL")
        || i.op()
            .operands
            .iter()
            .any(|o| o.output && o.field != Some("VDST"))
    {
        return Err(stop("DPP relative or additional destination"));
    }
    for (field, modifier) in ["VSRC0", "VSRC1"].into_iter().zip(modifiers) {
        if modifier != 0
            && !i.op().operands.iter().any(|o| {
                o.field == Some(field) && (o.format == "NUM_F32" || i.name() == "V_CNDMASK_B32")
            })
        {
            return Err(stop("DPP16 modifier requires FP32 source"));
        }
    }
    let plain = ordinary(i, bits & 255, i.field("VSRC1"))?;
    Ok(Shuffle {
        plain,
        control,
        modifiers,
        disabled,
    })
}

/// Check the same ordinary instruction and its implicit reads (including
/// VCC, accumulators and preserved halves) in both helper and CFG proofs.
pub(super) fn effect(i: &Inst, width: MaskWidth) -> Res<Effect> {
    let shuffle = decode(i, width)?;
    let p = &shuffle.plain;
    let dst = p.raw[0] >> 17 & 255;
    let vector = |words| Effect {
        words,
        mask: None,
        output: Output::Vector(dst),
    };
    if shuffle.disabled {
        if p.name() == "V_CVT_PKRTZ_F16_F32" {
            return Err(stop("DPP masked pack provenance"));
        }
        return Ok(vector(vec![256 + dst]));
    }
    if let Some(effect) = predicates::decode(p, width)? {
        return Ok(effect);
    }
    if let Some((_, sources)) = images::arithmetic(p) {
        return Ok(vector(sources));
    }
    if p.name() == "V_MOV_B32" {
        return Ok(vector(vec![p.raw[0] & 511]));
    }
    Err(stop(&format!("DPP ordinary ALU {}", p.name())))
}

fn modify(t: &mut Tx, mut bits: u32, flags: u32) -> u32 {
    if flags & 2 != 0 {
        bits = t.opk(op::BITWISE_AND, bits, 0x7fff_ffff);
    }
    if flags & 1 != 0 {
        bits = t.opk(op::BITWISE_XOR, bits, 0x8000_0000);
    }
    bits
}

/// Snapshot both sources before rebinding private function variables. Neither
/// temporary aliases VDST, even for vD = op(shuffle(vD), vD, old vD).
pub(super) fn emit(t: &mut Tx, i: &Inst, width: MaskWidth, lane: u32) -> Res<()> {
    let shuffle = decode(i, width)?;
    if shuffle.disabled {
        return Ok(());
    }
    let zero = t.cu(0);
    let src = t.vreg(i.raw[1] & 255, zero);
    let permuted = t.quad_permute(src, lane, shuffle.control);
    let a = modify(t, permuted, shuffle.modifiers[0]);
    let b = i.field("VSRC1").map(|r| {
        let bits = t.vreg(r, zero);
        modify(t, bits, shuffle.modifiers[1])
    });
    let dst = i.raw[0] >> 17 & 255;
    let x = dst ^ 1;
    let y = dst ^ 2;
    let plain = ordinary(i, x, b.map(|_| y))?;
    let saved = [x, y].map(|r| t.vregs.remove(&r));
    t.set_vreg(x, zero, a);
    if let Some(b) = b {
        t.set_vreg(y, zero, b);
    }
    let result = t.inst(&plain);
    for (r, previous) in [x, y].into_iter().zip(saved) {
        t.vregs.remove(&r);
        if let Some(v) = previous {
            t.vregs.insert(r, v);
        }
    }
    result
}
