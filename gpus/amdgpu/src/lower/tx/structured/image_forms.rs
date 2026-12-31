use super::super::{DECO_BINDING, DECO_DESCRIPTOR_SET};
use super::{Res, Tx, op, stop};
use crate::{Inst, ps5};
use relift_gpu_nv::spirv::glsl;

#[cfg(test)]
mod tests;
mod views;

pub mod compute_image;
pub mod fast;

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
    name.starts_with("IMAGE_SAMPLE")
        || name.starts_with("IMAGE_GATHER4")
        || samplerless(name)
        || name == "IMAGE_GET_LOD"
}

pub(super) fn samplerless(name: &str) -> bool {
    matches!(name, "IMAGE_LOAD" | "IMAGE_LOAD_MIP" | "IMAGE_GET_RESINFO")
}

pub(in crate::lower::tx) struct Form {
    pub(in crate::lower::tx) regs: Vec<u32>,
    dim: u32,
    lod: Lod,
    offset: bool,
    shadow: bool,
    gather: bool,
    half: bool,
    axes: usize,
    coords: usize,
}

pub(in crate::lower::tx) fn result_words(i: &Inst) -> u32 {
    let n = if i.name().starts_with("IMAGE_GATHER4") {
        4
    } else {
        (i.raw[0] & 0xf00).count_ones()
    };
    if i.raw[1] >> 31 != 0 {
        n.div_ceil(2)
    } else {
        n
    }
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

/// RDNA 2 §§8.2.2, 8.2.4–5: NSA names registers, not components.
/// Of the FAST forms, SAMPLE_L appends a level. RESINFO instead
/// takes one mip. Union repeated registers before discarding any bytes.
/// This describes address use only; the wave checks still gate emission.
pub(in crate::lower) fn address_bytes(i: &Inst, reg: u32) -> Option<u8> {
    let dim = (i.raw[0] >> 3 & 7) as usize;
    let count = match i.name() {
        "IMAGE_GET_RESINFO" => 1,
        "IMAGE_LOAD" | "IMAGE_SAMPLE_LZ" | "IMAGE_GATHER4_LZ" if dim < 6 => {
            views::SHAPES[dim].coords
        }
        "IMAGE_SAMPLE_L" if dim < 6 => views::SHAPES[dim].coords + 1,
        _ => return None,
    };
    let packed = i.raw[1] & (1 << 30) != 0;
    let words = if packed { count.div_ceil(2) } else { count };
    let mut bytes = 0;
    for (slot, addr) in tuple(i, words).ok()?.into_iter().enumerate() {
        if addr == reg {
            bytes |= if packed && 2 * slot + 1 == count {
                3
            } else {
                15
            };
        }
    }
    Some(bytes)
}

/// RDNA 2 §12.16. Columns of the ordinary view table used by FAST.
pub(in crate::lower::tx) fn fast_kind(i: &Inst) -> Option<usize> {
    match (i.name(), i.op().opcode) {
        ("IMAGE_LOAD", 0) => Some(0),
        ("IMAGE_SAMPLE_LZ", 39) => Some(1),
        ("IMAGE_SAMPLE_L", 36) => Some(2),
        ("IMAGE_GATHER4_LZ", 71) => Some(3),
        _ => None,
    }
}

pub(in crate::lower::tx) fn fast_class(i: &Inst) -> Option<u32> {
    let shape = views::SHAPES[(i.raw[0] >> 3 & 7) as usize];
    shape.fast[fast_kind(i)?]
}

pub(super) fn decode(i: &Inst) -> Res<Form> {
    decode_form(i, false)
}

pub(in crate::lower::tx) fn decode_form(i: &Inst, allow_line_fetch: bool) -> Res<Form> {
    decode_shape(i, allow_line_fetch && samplerless(i.name()))
}

pub(super) fn decode_pixel_view(i: &Inst) -> Res<Form> {
    decode_shape(i, matches!(i.op().opcode, 0 | 36 | 39))
}

pub(in crate::lower::tx) fn decode_geometry(i: &Inst) -> Res<Form> {
    decode_shape(i, samplerless(i.name()) || i.op().opcode == 39)
}

fn decode_shape(i: &Inst, allow_line: bool) -> Res<Form> {
    let [w, z, ..] = i.raw;
    let refuse = |why: &str| stop(&format!("{} {why}", i.name()));
    let fetch = samplerless(i.name());
    let opcode = match i.op().opcode {
        0 if fetch => 39,
        1 if fetch => 36,
        14 if fetch => 36,
        96 if i.name() == "IMAGE_GET_LOD" => 32,
        160 if ps5::sample_160(&i.raw) => 32,
        165 if ps5::sample_165(&i.raw) => 37,
        op @ 32..=63 => op,
        op @ 64..=95 if i.name().starts_with("IMAGE_GATHER4") => op,
        _ => return Err(refuse("unproved opcode")),
    };
    if fetch && z & 0x03e0_0000 != 0 {
        return Err(refuse("unexpected sampler field"));
    }
    if w & 0x0203_e0c0 != 0 || (!fetch && w & 0x1000 != 0) || z & 0x3c00_0000 != 0 || w & 0xf00 == 0
    {
        return Err(refuse(
            "normalized coordinates and clear modifiers required",
        ));
    }
    let dim = w >> 3 & 7;
    let shape = if allow_line && dim == 0 {
        views::SHAPES[0]
    } else {
        views::shape(dim, i).map_err(refuse)?
    };
    let (axes, coords) = (shape.axes, shape.coords);
    let (lod, clamp) = MODES[usize::from(opcode) & 7];
    let offset = opcode & 16 != 0;
    let shadow = opcode & 8 != 0;
    let gather = opcode >= 64;
    if gather && (dim == 2 || (w & 0xf00).count_ones() != 1) {
        return Err(refuse(
            "gather requires a single component and a 2D or array view",
        ));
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
    let words = match i.name() {
        "IMAGE_GET_RESINFO" if z >> 31 != 0 || dim == 1 && w & 0x400 != 0 => {
            return Err(refuse("unproved depth or packed result"));
        }
        "IMAGE_GET_RESINFO" => 1,
        "IMAGE_GET_LOD" if z >> 31 != 0 || dim != 1 || w & 0xc00 != 0 => {
            return Err(refuse("requires a 2D floating-point LOD pair"));
        }
        _ => words,
    };
    let regs = tuple(i, words)?;
    Ok(Form {
        regs,
        dim,
        lod,
        offset,
        shadow,
        gather,
        half,
        axes,
        coords,
    })
}

pub(super) fn explicit(i: &Inst) -> Res<()> {
    let form = decode(i)?;
    if form.gather || !matches!(form.lod, Lod::Zero | Lod::Level | Lod::Grad) {
        return Err(stop("image retirement needs explicit LOD or quad proof"));
    }
    Ok(())
}

fn constant_offset(t: &mut Tx, previous: Option<&Inst>, reg: u32, axes: usize) -> Res<u32> {
    let Some(mov) = previous.filter(|i| i.raw[0] == (0x7e00_02ff | (reg << 17))) else {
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

#[derive(Eq, Ord, PartialEq, PartialOrd)]
pub(super) struct View {
    dim: u32,
    depth: bool,
    clamp: bool,
    access: &'static str,
}

pub(super) fn view(i: &Inst) -> Res<View> {
    let form = decode(i)?;
    let access = match i.name() {
        name if samplerless(name) || name == "IMAGE_GET_LOD" => name,
        _ if form.gather => "gather",
        _ => "sample",
    };
    let clamp = form.gather || i.name().split('_').any(|part| part == "CL");
    Ok(View {
        dim: form.dim,
        depth: form.shadow,
        clamp,
        access,
    })
}

pub(super) fn bind(t: &mut Tx, sampled: u32) -> u32 {
    let var = t.io_var(0, sampled, None, None);
    t.m.deco(var, DECO_DESCRIPTOR_SET, &[1]);
    t.m.deco(var, DECO_BINDING, &[t.image_binding()]);
    t.plane_image += 1;
    var
}

struct Address {
    values: Vec<u32>,
    valid: u32,
    ty: u32,
}

impl Address {
    fn checked(
        t: &mut Tx,
        regs: &[u32],
        coords: usize,
        half: bool,
        lane: u32,
        size: u32,
        ty: u32,
    ) -> Self {
        let mut values = Vec::new();
        let mut valid = None;
        for k in 0..coords {
            let reg = regs[if half { k / 2 } else { k }];
            let mut coord = t.vreg(reg, lane);
            if half {
                coord = if k % 2 == 0 {
                    t.opk(op::BITWISE_AND, coord, 65535)
                } else {
                    t.opk(op::SHIFT_RIGHT_LOGICAL, coord, 16)
                };
            }
            values.push(coord);
            let limit = if coords == 1 {
                size
            } else {
                t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[size, k as u32])
            };
            let inside = t.test(op::U_LESS_THAN, coord, limit);
            valid = Some(valid.map_or(inside, |prior| t.and_b(prior, inside)));
        }
        Self {
            values,
            valid: valid.unwrap(),
            ty,
        }
    }

    fn access(self, t: &mut Tx, body: impl FnOnce(&mut Tx, u32)) -> Res<()> {
        t.when(self.valid, |t| {
            let coord = if self.values.len() == 1 {
                self.values[0]
            } else {
                t.m.emit(op::COMPOSITE_CONSTRUCT, self.ty, &self.values)
            };
            body(t, coord);
            Ok(())
        })
    }

    fn fetch(
        self,
        t: &mut Tx,
        i: &Inst,
        lane: u32,
        view: u32,
        component: u32,
        write: impl FnOnce(&mut Tx, u32),
    ) -> Res<()> {
        let zero = t.cu(0);
        let dst = i.raw[1] >> 8 & 255;
        for k in 0..result_words(i) {
            t.set_vreg(dst + k, lane, zero);
        }
        self.access(t, |t, coord| {
            let rgba = t.m.t_vec(component, 4);
            let result = t.m.emit(op::IMAGE_FETCH, rgba, &[view, coord, 2, zero]);
            write(t, result);
        })
    }
}

impl Form {
    pub(in crate::lower::tx) fn types(&self, t: &mut Tx, float: u32) -> (u32, u32) {
        let view = views::SHAPES[self.dim as usize];
        if self.dim == 0 {
            relift_gpu_nv::spirv::inst(&mut t.m.caps, op::CAPABILITY, &[43]);
        }
        let image = t.m.t_image([
            float,
            view.spv,
            u32::from(self.shadow),
            u32::from(view.array),
            0,
            1,
            0,
        ]);
        (image, t.m.t_sampled_image(image))
    }

    fn resource(&self, t: &mut Tx, float: u32) -> (u32, u32) {
        let (image, sampled) = self.types(t, float);
        let var = t.sampler_var.unwrap_or_else(|| bind(t, sampled));
        (image, t.m.emit(op::LOAD, sampled, &[var]))
    }

    fn fetch(
        &self,
        t: &mut Tx,
        i: &Inst,
        previous: Option<&Inst>,
        image: u32,
        resource: u32,
        lane: u32,
    ) -> Res<()> {
        if self.lod == Lod::Level {
            let dst = self.regs.last().unwrap() << 17;
            if !previous.is_some_and(|mov| {
                mov.raw[0] == (0x7e00_0280 | dst)
                    || (mov.raw[0] == (0x7e00_02ff | dst) && mov.raw[1] == 0)
            }) {
                return Err(stop(&format!("{} needs proved level zero", i.name())));
            }
        }
        self.fetch_zero(t, i, image, resource, lane)
    }

    /// The caller has proved zero statically or guarded the actual lane level.
    fn fetch_zero(&self, t: &mut Tx, i: &Inst, image: u32, resource: u32, lane: u32) -> Res<()> {
        relift_gpu_nv::spirv::inst(&mut t.m.caps, op::CAPABILITY, &[50]);
        let view = t.m.emit(100, image, &[resource]);
        let zero = t.cu(0);
        let ty = if self.coords == 1 {
            t.u32t
        } else {
            t.m.t_vec(t.u32t, self.coords as u32)
        };
        let size = t.m.emit(op::IMAGE_QUERY_SIZE_LOD, ty, &[view, zero]);
        if i.name() == "IMAGE_GET_RESINFO" {
            let mask = i.raw[0] >> 8 & 15;
            let mut dst = i.raw[1] >> 8 & 255;
            for k in 0..4 {
                if mask & (1 << k) != 0 {
                    let value = if k == 3 {
                        t.m.emit(op::IMAGE_QUERY_LEVELS, t.u32t, &[view])
                    } else if self.coords == 1 {
                        size
                    } else {
                        t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[size, k])
                    };
                    t.set_vreg(dst, lane, value);
                    dst += 1;
                }
            }
            return Ok(());
        }
        let address = Address::checked(t, &self.regs, self.coords, self.half, lane, size, ty);
        let float = t.m.t_f32();
        address.fetch(t, i, lane, view, float, |t, result| {
            self.write(t, i, float, result, lane);
        })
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
            let values: Vec<_> = (0..4)
                .filter(|c| i.raw[0] & (0x100 << c) != 0)
                .map(|c| t.m.emit(op::COMPOSITE_EXTRACT, float, &[result, c]))
                .collect();
            for (k, pair) in values.as_chunks::<2>().0.iter().enumerate() {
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
    emit_lane(t, i, previous, &form, float, lane)
}

/// PIX1 only, after the dynamic integer-level check and before any write.
pub(super) fn guarded_fetch(t: &mut Tx, i: &Inst, form: &Form, float: u32, lane: u32) -> Res<()> {
    let (image, resource) = form.resource(t, float);
    form.fetch_zero(t, i, image, resource, lane)
}

pub(in crate::lower::tx) fn emit_lane(
    t: &mut Tx,
    i: &Inst,
    previous: Option<&Inst>,
    form: &Form,
    float: u32,
    lane: u32,
) -> Res<()> {
    let (image, resource) = form.resource(t, float);
    if samplerless(i.name()) {
        return form.fetch(t, i, previous, image, resource, lane);
    }
    let mut regs = form.regs.iter().copied();
    let offset = if form.offset {
        Some(constant_offset(
            t,
            previous,
            regs.next().unwrap(),
            form.axes,
        )?)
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
        Lod::Bias => {
            operands.push(bias.unwrap());
            1
        }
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
    if form.dim == 3 {
        views::cube(t, float, &mut body);
    }
    let coord = if form.coords == 1 {
        body[0]
    } else {
        vector(t, float, &body[..form.coords])
    };
    if i.name() == "IMAGE_GET_LOD" {
        relift_gpu_nv::spirv::inst(&mut t.m.caps, op::CAPABILITY, &[50]);
        let pair = t.m.t_vec(float, 2);
        let lod = t.m.emit(op::IMAGE_QUERY_LOD, pair, &[resource, coord]);
        form.write(t, i, float, lod, lane);
        return Ok(());
    }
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
    let ty = if form.shadow {
        float
    } else {
        t.m.t_vec(float, 4)
    };
    let result = t.m.emit(opcode, ty, &args);
    form.write(t, i, float, result, lane);
    Ok(())
}
