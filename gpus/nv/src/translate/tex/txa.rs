//! Maxwell TXA: provisional logical texel address, not a guest byte address.
//! SM53 exposes a bound handle, one source group, NDV and a result mask,
//! but no dimension. Use TXQ's view selection and TMML's fragment LOD. The
//! address tuple and clamp-to-edge convention still need GM20B measurements.

use super::{Ctx, Dim, Handle, Kind, Res, Stage, bad, glsl, op, query_by_dim, txq_of};

pub(super) fn address(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let Handle::Bound { bank, offset } = w.tex.handle else {
        return bad("TXA without a bound handle");
    };
    let key = (bank, offset);
    c.iface.textures.insert(key);
    let h = c.load_cbuf(bank, i64::from(offset))?;
    c.cap(50);
    let src = [0, 1, 2, 3].map(|n| c.load_reg(w.ra.saturating_add(n)));
    let addr = |c: &mut Ctx, d| address_of(c, d, h, src);
    let v = match c.tex.dim(key) {
        Some(Dim::D1) if c.uniform_texel_buffers => {
            let sel = c.texture_dim_spec(key, Dim::D1);
            c.texture_1d_or_buffer(sel, |c, d| Ok(addr(c, d)))?
        }
        Some(d) => addr(c, d),
        None => {
            let sel = c.texture_dim_spec(key, Dim::D2);
            query_by_dim(c, sel, addr)
        }
    };
    c.tex_result(v, u32::from(w.mask), 0);
    Ok(())
}

fn project(c: &mut Ctx, [x, y, z]: [u32; 3]) -> [u32; 3] {
    let f = c.f32t();
    let u = c.u32t();
    let b = c.boolt();
    let zero = c.m.c_f32(0);
    let half = c.m.c_f32(0.5f32.to_bits());
    let [ax, ay, az] = [x, y, z].map(|a| c.ext(f, glsl::F_ABS, &[a]));
    let xy = c.ext(f, glsl::N_MAX, &[ax, ay]);
    let major = c.ext(f, glsl::N_MAX, &[xy, az]);
    let mut result = [zero, zero, c.m.c_u32(0)];
    let [nx, ny, nz] = [x, y, z].map(|a| c.m.emit(op::F_NEGATE, f, &[a]));
    for (face, axis, s, t) in [
        (0, x, nz, ny),
        (1, nx, z, ny),
        (2, y, x, z),
        (3, ny, x, nz),
        (4, z, x, ny),
        (5, nz, nx, ny),
    ] {
        let use_face = c.m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[axis, major]);
        let face = c.m.c_u32(face);
        result[2] = c.select(u, use_face, face, result[2]);
        for (dst, coord) in result.iter_mut().zip([s, t]) {
            *dst = c.select(f, use_face, coord, *dst);
        }
    }
    for v in &mut result[..2] {
        let ratio = c.m.emit(op::F_DIV, f, &[*v, major]);
        let scaled = c.m.emit(op::F_MUL, f, &[ratio, half]);
        *v = c.m.emit(op::F_ADD, f, &[scaled, half]);
    }
    result
}

fn address_of(c: &mut Ctx, d: Dim, h: u32, src: [u32; 4]) -> u32 {
    let u = c.u32t();
    let f = c.f32t();
    let zero = c.m.c_u32(0);
    let fz = c.m.c_f32(0);
    let one = c.m.c_f32(1f32.to_bits());
    let [x, y, z] = if d.arrayed() {
        [src[1], src[2], src[3]]
    } else {
        [src[0], src[1], src[2]]
    }
    .map(|v| c.as_float(v));
    let mip = if c.stage == Stage::Fragment && !d.ms() && d != Dim::Buffer {
        let coord = c.tx_fvec(&[x, y, z][..d.coords()]);
        let (sampled, _) = c.sampled(Kind::Float, d, h, false);
        let v2 = c.m.t_vec(f, 2);
        let lod = c.m.emit(op::IMAGE_QUERY_LOD, v2, &[sampled, coord]);
        let level = c.m.emit(op::COMPOSITE_EXTRACT, f, &[lod, 0]);
        let positive = c.ext(f, glsl::N_MAX, &[level, fz]);
        c.m.emit(op::CONVERT_F_TO_U, u, &[positive])
    } else {
        zero
    };
    let size = txq_of(c, d, h, false, Some(mip));
    let [s, t, face] = if d.cube() {
        project(c, [x, y, z])
    } else {
        [x, y, zero]
    };
    let mut out = [zero, zero, face, mip];
    let clamp = |c: &mut Ctx, k: usize, value: u32, normalized: bool| {
        let extent = c.m.emit(op::COMPOSITE_EXTRACT, u, &[size, k as u32]);
        let edge = c.tx_opk(op::I_SUB, extent, 1);
        let index = if normalized {
            let unit = c.ext(f, glsl::N_CLAMP, &[value, fz, one]);
            let length = c.tx_u2f(extent);
            let scaled = c.m.emit(op::F_MUL, f, &[unit, length]);
            c.m.emit(op::CONVERT_F_TO_U, u, &[scaled])
        } else {
            value
        };
        c.ext(u, glsl::U_MIN, &[index, edge])
    };
    if d == Dim::Buffer {
        out[0] = clamp(c, 0, src[0], false);
    } else {
        for (k, v) in [s, t, z]
            .into_iter()
            .take(if d.cube() { 2 } else { d.coords() })
            .enumerate()
        {
            out[k] = clamp(c, k, v, true);
        }
    }
    if d.arrayed() {
        let k = d.size_len() - 1;
        let packed = c.and_k(src[0], 0xffff);
        let layer = clamp(c, k, packed, false);
        out[k] = if d.cube() {
            let base = c.tx_opk(op::I_MUL, layer, 6);
            c.ib(op::I_ADD, base, face)
        } else {
            layer
        };
    }
    c.tx_uvec4_of(out)
}
