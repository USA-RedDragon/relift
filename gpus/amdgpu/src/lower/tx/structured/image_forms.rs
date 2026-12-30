use super::super::{DECO_BINDING, DECO_DESCRIPTOR_SET};
use super::{Res, Tx, op, stop};
use crate::{Inst, ps5};
use relift_gpu_nv::spirv::glsl;

#[cfg(test)]
mod tests;

#[derive(Clone, Copy, PartialEq)]
enum Lod {
    Implicit,
    Grad,
    Level,
    Bias,
    Zero,
}

/// RDNA 2 tables 43–44 and §8.2.5. Bits 3 and 4 add PCF and offsets.
const MODES: [(Lod, bool); 8] = [
    (Lod::Implicit, false),
    (Lod::Implicit, true),
    (Lod::Grad, false),
    (Lod::Grad, true),
    (Lod::Level, false),
    (Lod::Bias, false),
    (Lod::Bias, true),
    (Lod::Zero, false),
];

pub(super) fn sampled(name: &str) -> bool {
    name.starts_with("IMAGE_SAMPLE") || name.starts_with("IMAGE_GATHER4")
}

pub(super) struct Form {
    pub(super) regs: Vec<u32>,
    dim: u32,
    lod: Lod,
    offset: bool,
    shadow: bool,
    gather: bool,
    half: bool,
    axes: usize,
    coords: usize,
}

pub(super) fn result_words(i: &Inst) -> u32 {
    let n = if i.name().starts_with("IMAGE_GATHER4") { 4 } else { (i.raw[0] & 0xf00).count_ones() };
    if i.raw[1] >> 31 != 0 { n.div_ceil(2) } else { n }
}

fn tuple(i: &Inst, count: usize) -> Res<Vec<u32>> {
    let [w, z, ..] = i.raw;
    let first = z & 255;
    let nsa = (w >> 1 & 3) as usize;
    if nsa == 0 {
        let end = first + count as u32;
        if end > 256 {
            return Err(stop("image address span"));
        }
        return Ok((first..end).collect());
    }
    if nsa != (count - 1).div_ceil(4) {
        return Err(stop("image NSA length"));
    }
    let mut regs = vec![first];
    for k in 0..4 * nsa {
        let reg = i.raw[2 + k / 4] >> (8 * (k % 4)) & 255;
        if k + 1 < count {
            regs.push(reg);
        } else if reg != 0 {
            return Err(stop("image NSA padding"));
        }
    }
    Ok(regs)
}

pub(super) fn decode(i: &Inst) -> Res<Form> {
    let [w, z, ..] = i.raw;
    let refuse = |why: &str| stop(&format!("{} {why}", i.name()));
    let opcode = match i.op().opcode {
        160 if ps5::sample_160(&i.raw) => 32,
        165 if ps5::sample_165(&i.raw) => 37,
        op @ 32..=63 => op,
        op @ 64..=95 if i.name().starts_with("IMAGE_GATHER4") => op,
        _ => return Err(refuse("unproved opcode")),
    };
    if w & 0x0203_f0c0 != 0 || z & 0x3c00_0000 != 0 || w & 0xf00 == 0 {
        return Err(refuse("normalized coordinates and clear modifiers required"));
    }
    let dim = w >> 3 & 7;
    let (axes, coords): (usize, usize) = match dim {
        1 => (2, 2),
        2 => (3, 3),
        5 => (2, 3),
        _ => return Err(refuse("unsupported image view dimension")),
    };
    let (lod, clamp) = MODES[opcode as usize & 7];
    let offset = opcode & 16 != 0;
    let shadow = opcode & 8 != 0;
    let gather = opcode >= 64;
    if gather && (dim == 2 || (w & 0xf00).count_ones() != 1) {
        return Err(refuse("gather requires a single component and a 2D or array view"));
    }
    if shadow && (dim != 1 || w & 0xf00 != 0x100) {
        return Err(refuse("comparison requires D32 2D red"));
    }
    let half = z & (1 << 30) != 0;
    if half && matches!(lod, Lod::Grad | Lod::Bias) {
        return Err(refuse("packed slope or bias layout"));
    }
    if !gather && z >> 31 != 0 && !(w & 0xf00).count_ones().is_multiple_of(2) {
        return Err(refuse("D16 partial result word"));
    }
    let prefix = usize::from(offset) + usize::from(lod == Lod::Bias) + usize::from(shadow);
    let slopes = if lod == Lod::Grad { 2 * axes } else { 0 };
    let body = coords + usize::from(clamp || lod == Lod::Level);
    let words = prefix + slopes + if half { body.div_ceil(2) } else { body };
    let regs = tuple(i, words)?;
    Ok(Form { regs, dim, lod, offset, shadow, gather, half, axes, coords })
}

fn constant_offset(t: &mut Tx, previous: Option<&Inst>, reg: u32, axes: usize) -> Res<u32> {
    let Some(mov) = previous.filter(|i| i.raw[0] == (0x7e00_02ff | reg << 17)) else {
        return Err(stop("image offset needs adjacent literal V_MOV_B32"));
    };
    let mut components = Vec::new();
    for k in 0..axes {
        let value = ((mov.raw[1] >> (8 * k)) << 26) as i32 >> 26;
        if !(-8..=7).contains(&value) {
            return Err(stop("image offset outside portable range"));
        }
        components.push(t.m.c_i32(value));
    }
    let ty = t.m.t_vec(t.i32t, axes as u32);
    Ok(t.m.c_composite(ty, &components))
}

fn vector(t: &mut Tx, float: u32, values: &[u32]) -> u32 {
    let ty = t.m.t_vec(float, values.len() as u32);
    t.m.emit(op::COMPOSITE_CONSTRUCT, ty, values)
}

impl Form {
    fn resource(&self, t: &mut Tx, float: u32) -> u32 {
        let view = if self.dim == 2 { 2 } else { 1 };
        let image = t.m.t_image([float, view, u32::from(self.shadow), u32::from(self.dim == 5), 0, 1, 0]);
        let sampled = t.m.t_sampled_image(image);
        let var = t.io_var(0, sampled, None, None);
        t.m.deco(var, DECO_DESCRIPTOR_SET, &[1]);
        let slot = t.image_binding();
        t.m.deco(var, DECO_BINDING, &[slot]);
        t.plane_image += 1;
        t.m.emit(op::LOAD, sampled, &[var])
    }

    fn write(&self, t: &mut Tx, i: &Inst, float: u32, result: u32, lane: u32) {
        let dst = i.raw[1] >> 8 & 255;
        let mut output = *i;
        if self.gather {
            output.raw[0] |= 0xf00;
        }
        let i = &output;
        if self.shadow && !self.gather {
            let bits = t.u(result);
            t.set_vreg(dst, lane, bits);
        } else if i.raw[1] >> 31 == 0 {
            t.write_sample(i, dst, lane, float, result);
        } else {
            let values: Vec<_> = (0..4).filter(|c| i.raw[0] & (0x100 << c) != 0)
                .map(|c| t.m.emit(op::COMPOSITE_EXTRACT, float, &[result, c])).collect();
            for (k, pair) in values.chunks_exact(2).enumerate() {
                let v = vector(t, float, pair);
                let bits = t.ext(t.u32t, glsl::PACK_HALF_2X16, &[v]);
                t.set_vreg(dst + k as u32, lane, bits);
            }
        }
    }
}

pub(super) fn emit(t: &mut Tx, i: &Inst, previous: Option<&Inst>) -> Res<()> {
    let form = decode(i)?;
    if form.dim == 1 && i.raw[1] >> 30 == 0 && matches!(i.op().opcode, 32 | 160 | 165) {
        return t.sample_single_level(i);
    }
    let float = t.m.t_f32();
    let lane = t.cu(0);
    let resource = form.resource(t, float);
    let mut regs = form.regs.iter().copied();
    let offset = if form.offset {
        Some(constant_offset(t, previous, regs.next().unwrap(), form.axes)?)
    } else {
        None
    };
    let mut scalar = || {
        let bits = t.vreg(regs.next().unwrap(), lane);
        t.f(bits)
    };
    let bias = (form.lod == Lod::Bias).then(&mut scalar);
    let reference = form.shadow.then(&mut scalar);
    let mut operands = Vec::new();
    let mut flags = match form.lod {
        Lod::Implicit => 0,
        Lod::Bias => { operands.push(bias.unwrap()); 1 },
        Lod::Grad => {
            let gradients: Vec<_> = (0..2 * form.axes).map(|_| scalar()).collect();
            for slope in gradients.chunks_exact(form.axes) {
                operands.push(vector(t, float, slope));
            }
            4
        }
        Lod::Level | Lod::Zero => 2,
    };
    let mut body = Vec::new();
    for reg in regs {
        let bits = t.vreg(reg, lane);
        if form.half {
            let ty = t.m.t_vec(float, 2);
            let pair = t.ext(ty, glsl::UNPACK_HALF_2X16, &[bits]);
            for k in 0..2 {
                body.push(t.m.emit(op::COMPOSITE_EXTRACT, float, &[pair, k]));
            }
        } else {
            body.push(t.f(bits));
        }
    }
    let coord = vector(t, float, &body[..form.coords]);
    if form.gather {
        let component = (i.raw[0] >> 8 & 15).trailing_zeros();
        let (opcode, last) = match reference {
            Some(reference) => (op::IMAGE_DREF_GATHER, reference),
            None => (op::IMAGE_GATHER, t.cu(component)),
        };
        let mut args = vec![resource, coord, last];
        if let Some(offset) = offset {
            args.extend([8, offset]);
        }
        let rgba = t.m.t_vec(float, 4);
        let result = t.m.emit(opcode, rgba, &args);
        form.write(t, i, float, result, lane);
        return Ok(());
    }
    if form.lod == Lod::Level {
        operands.push(body[form.coords]);
    } else if form.lod == Lod::Zero {
        operands.push(t.m.c_f32(0));
    }
    if let Some(offset) = offset {
        flags |= 8;
        operands.push(offset);
    }
    let mut args = vec![resource, coord];
    args.extend(reference);
    if flags != 0 {
        args.push(flags);
        args.extend(operands);
    }
    let opcode = match (form.shadow, flags & 6 != 0) {
        (false, false) => op::IMAGE_SAMPLE_IMPLICIT_LOD,
        (false, true) => op::IMAGE_SAMPLE_EXPLICIT_LOD,
        (true, false) => op::IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
        (true, true) => op::IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
    };
    let ty = if form.shadow { float } else { t.m.t_vec(float, 4) };
    let result = t.m.emit(opcode, ty, &args);
    form.write(t, i, float, result, lane);
    Ok(())
}
