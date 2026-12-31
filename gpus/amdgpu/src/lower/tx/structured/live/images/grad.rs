//! Conditional Q extension. Capture only a proved affine position slice at
//! entry. No guest register, descriptor, memory or helper fault is used there.
//! The caller must still prove ordinary PIX1 readiness and issue, link exact
//! fine-rate position XY at every quad center and authorize the mip chain.

use super::super::exits::{Action, Exits};
use super::{DOMAIN, Inst, Res, Table, Tx, guard, image_forms, op, operands, reject, stop};
use crate::cfg::{Flow, Graph};

#[cfg(test)]
mod tests;
pub(in super::super) mod uv;

#[derive(Clone, Copy)]
struct Term {
    axis: u32,
    scale: u32,
}

pub(in super::super) struct Plan {
    sites: Vec<Inst>,
    uv: [Term; 2],
}

pub(in super::super) struct Slopes<'a> {
    sites: &'a [Inst],
    uv: u32,
    dx: u32,
    dy: u32,
}

pub(in super::super) struct Resources<'a> {
    table: Table<'a>,
    slopes: Slopes<'a>,
}

impl Plan {
    /// The first memory instruction must be the only implicit operation.
    /// No loop may reenter the prefix. Exits has verified the saved mask,
    /// WQM source, width and terminal restore on this exact normalized graph.
    pub(in super::super) fn prove(graph: &Graph, exits: &Exits, addr: u32) -> Res<Self> {
        if addr != 0x302 {
            return Err(stop("PIX1 derivative position XY launch"));
        }
        let first = graph
            .nodes
            .iter()
            .position(|n| n.inst.encoding().name.contains("MIMG"))
            .ok_or_else(|| stop("PIX1 derivative missing sample"))?;
        if graph
            .nodes
            .iter()
            .skip(first)
            .any(|n| n.flow.successors().any(|to| to <= first))
        {
            return Err(stop("PIX1 derivative backedge"));
        }
        if graph.nodes[..first]
            .iter()
            .enumerate()
            .any(|(k, node)| node.flow != Flow::Next(k + 1))
        {
            return Err(stop("PIX1 derivative nonuniform reach"));
        }
        let mut terms = [None; 256];
        for axis in 0..2 {
            terms[2 + axis] = Some(Term {
                axis: axis as u32,
                scale: 1.0f32.to_bits(),
            });
        }
        let mut whole = false;
        for (k, node) in graph.nodes[..first].iter().enumerate() {
            match exits.action(k) {
                Action::Save(_) => continue,
                Action::Whole => {
                    whole = true;
                    continue;
                }
                Action::Ordinary => (),
                _ => return Err(stop("PIX1 derivative switched-off peer")),
            }
            let i = &node.inst;
            let w = i.raw[0];
            let dst = ((w >> 17) & 255) as usize;
            match (i.name(), i.encoding().name) {
                ("S_NOP" | "S_WAITCNT", _) => (),
                ("V_MOV_B32", "ENC_VOP1") if whole && w & 256 != 0 => {
                    terms[dst] = terms[(w & 255) as usize];
                }
                ("V_MUL_F32", "ENC_VOP2" | "VOP2_INST_LITERAL") if whole => {
                    let src = ((w >> 9) & 255) as usize;
                    let term =
                        terms[src].ok_or_else(|| stop("PIX1 derivative undefined source"))?;
                    let scale = match w & 511 {
                        240 => 0.5f32.to_bits(),
                        242 => 1.0f32.to_bits(),
                        255 if i.words() == 2 => i.raw[1],
                        _ => return Err(stop("PIX1 derivative dynamic scale")),
                    };
                    if term.scale != 1.0f32.to_bits()
                        || scale & 0x007f_ffff != 0
                        || !(113..=127).contains(&(scale >> 23))
                    {
                        return Err(stop("PIX1 derivative non-dyadic or repeated scale"));
                    }
                    terms[dst] = Some(Term { scale, ..term });
                }
                (_, "ENC_SMEM" | "ENC_MUBUF" | "ENC_MTBUF" | "ENC_FLAT_GLBL") => {
                    return Err(stop("PIX1 derivative prior memory or fault"));
                }
                _ if !whole => return Err(stop("PIX1 derivative switched-off producer")),
                _ => return Err(stop("PIX1 derivative unproved coordinate producer")),
            }
        }
        if !whole {
            return Err(stop("PIX1 derivative switched-off sample"));
        }
        let sites: Vec<_> = graph
            .nodes
            .iter()
            .filter(|n| n.inst.encoding().name.contains("MIMG"))
            .map(|n| n.inst)
            .collect();
        let sample = &sites[0];
        match sample.name() {
            "IMAGE_SAMPLE" => (),
            "IMAGE_SAMPLE_CL" | "IMAGE_SAMPLE_B_CL" => return Err(stop("PIX1 derivative clamp")),
            "IMAGE_SAMPLE_B" => return Err(stop("PIX1 derivative bias")),
            _ => return Err(stop("PIX1 derivative prior image or unsupported form")),
        }
        let (_, coords, _) = operands(sample, true)?;
        let [u, v] = coords.as_slice() else {
            return Err(stop("PIX1 derivative coordinate layout"));
        };
        let [Some(u), Some(v)] = [terms[*u as usize], terms[*v as usize]] else {
            return Err(stop("PIX1 derivative undefined coordinate"));
        };
        if u.axis == v.axis {
            return Err(stop("PIX1 derivative nonorthogonal axes"));
        }
        for site in &sites[1..] {
            if super::class(site) != 1 {
                return Err(stop("PIX1 derivative later view class"));
            }
            super::access(site).map_err(|_| stop("PIX1 derivative later unproved image"))?;
        }
        Ok(Self { sites, uv: [u, v] })
    }

    /// Emit at function entry, before even the helper-return branch. The
    /// sampled XY, both row differences and both column differences are exact
    /// for finite half-integer pixel centers and these power-of-two scales.
    pub(in super::super) fn capture(&self, t: &mut Tx) -> Slopes<'_> {
        let float = t.m.t_f32();
        let vec4 = t.m.t_vec(float, 4);
        let vec2 = t.m.t_vec(float, 2);
        let var = t.io_var(1, vec4, None, Some(15));
        let pos = t.m.emit(op::LOAD, vec4, &[var]);
        let values = self.uv.map(|term| {
            let x = t.m.emit(op::COMPOSITE_EXTRACT, float, &[pos, term.axis]);
            let factor = t.m.c_f32(term.scale);
            t.m.emit(op::F_MUL, float, &[x, factor])
        });
        let uv = t.m.emit(op::COMPOSITE_CONSTRUCT, vec2, &values);
        const DP_DX: u16 = 207;
        const DP_DY: u16 = 208;
        let dx = t.m.emit(DP_DX, vec2, &[uv]);
        let dy = t.m.emit(DP_DY, vec2, &[uv]);
        Slopes {
            sites: &self.sites,
            uv,
            dx,
            dy,
        }
    }
}

impl<'a> Slopes<'a> {
    pub(in super::super) fn init(
        self,
        t: &mut Tx,
        fault: u32,
        capacity: u32,
    ) -> Res<Resources<'a>> {
        let table = Table::build(t, fault, capacity, self.sites, true, None)?;
        Ok(Resources {
            table,
            slopes: self,
        })
    }
}

impl Resources<'_> {
    /// Invoke only on the original issue path. Nothing in this branch takes
    /// derivatives or exposes a neighbor's descriptor, health or result.
    pub(in super::super) fn emit(&self, t: &mut Tx, lane: u32, use_id: u32) -> Res<()> {
        if use_id != 1 {
            return self.table.emit(t, lane, use_id);
        }
        if t.sampler_var.is_some() {
            return Err(stop("PIX1 sampler binding"));
        }
        let i = &self.table.sites[0];
        let (regs, coords, dst) = operands(i, true)?;
        let form = image_forms::decode(i)?;
        let fault = self.table.fault;
        guard(t, fault, |t| {
            let words = std::array::from_fn(|k| t.sreg(regs[k]));
            let pair = self.table.lookup(t, use_id, words, false);
            mip_domain(t, fault, words);
            let float = t.m.t_f32();
            for (axis, reg) in coords.into_iter().enumerate() {
                let component =
                    t.m.emit(op::COMPOSITE_EXTRACT, float, &[self.slopes.uv, axis as u32]);
                let expected = t.u(component);
                let actual = t.vreg(reg, lane);
                let mismatch = t.test(op::I_NOT_EQUAL, actual, expected);
                reject(t, fault, mismatch, DOMAIN);
            }
            self.table
                .dispatch(t, super::Binding::Switch(pair), 1, |t, float, var| {
                    let (_, ty) = form.types(t, float);
                    let resource = t.m.emit(op::LOAD, ty, &[var]);
                    let rgba = t.m.t_vec(float, 4);
                    let Slopes { uv, dx, dy, .. } = self.slopes;
                    const GRAD: u32 = 4;
                    let color = t.m.emit(
                        op::IMAGE_SAMPLE_EXPLICIT_LOD,
                        rgba,
                        &[resource, uv, GRAD, dx, dy],
                    );
                    t.write_sample(i, dst.start, lane, float, color);
                    Ok(())
                })
        })
    }
}

/// Reuse the baseline domain after checking the two mip fields separately.
/// Only base zero, LAST_LEVEL == MAX_MIP, nearest XY and nearest mip.
fn mip_domain(t: &mut Tx, fault: u32, mut words: [u32; 12]) {
    let last = t.opk(op::SHIFT_RIGHT_LOGICAL, words[3], 16);
    let last = t.opk(op::BITWISE_AND, last, 15);
    let max = t.opk(op::SHIFT_LEFT_LOGICAL, last, 4);
    let mismatch = t.test(op::I_NOT_EQUAL, words[5], max);
    reject(t, fault, mismatch, DOMAIN);
    let bad = t.testk(op::I_NOT_EQUAL, words[10], 1 << 26);
    reject(t, fault, bad, DOMAIN);
    let lo = t.opk(op::SHIFT_RIGHT_LOGICAL, words[1], 30);
    let hi = t.opk(op::BITWISE_AND, words[2], 4095);
    let shifted = t.opk(op::SHIFT_LEFT_LOGICAL, hi, 2);
    let w = t.op(op::BITWISE_OR, lo, shifted);
    let h = t.opk(op::SHIFT_RIGHT_LOGICAL, words[2], 14);
    let h = t.opk(op::BITWISE_AND, h, 16383);
    for dim in [w, h] {
        let size = t.opk(op::I_ADD, dim, 1);
        let extra = t.op(op::BITWISE_AND, size, dim);
        let bad = t.nz(extra);
        reject(t, fault, bad, DOMAIN);
    }
    let axes = t.op(op::BITWISE_OR, w, h);
    let size = t.opk(op::I_ADD, axes, 1);
    let tail = t.op(op::SHIFT_RIGHT_LOGICAL, size, last);
    let empty = t.testk(op::I_EQUAL, tail, 0);
    reject(t, fault, empty, DOMAIN);
    words[3] = t.opk(op::BITWISE_AND, words[3], !0xf0000);
    words[5] = t.cu(0);
    super::views::domain(t, fault, words, false, 1);
}
