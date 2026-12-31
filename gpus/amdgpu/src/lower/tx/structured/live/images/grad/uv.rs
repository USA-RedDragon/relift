//! First implicit sample with a closed perspective-center UV slice. This
//! proof is additional to PIX1 linkage, issue, readiness and exit proofs.
//! The caller certifies finite helper interpolation on the same primitive
//! and fine-rate raster grid, including extrapolation outside coverage.

use super::super::super::reads;
use super::{Action, Exits, Flow, Graph, Inst, Res, Slopes, Tx, op, operands, stop};
use crate::lower::salu::F32_INLINE;
use crate::lower::tx::structured::scalar;
use crate::lower::{Options, SampledInputs, pixel_primitive_mask_move};

#[cfg(test)]
mod tests;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Value {
    Param(u32),
    Bits(u32),
}

pub(in super::super::super) struct Plan {
    sites: Vec<Inst>,
    uv: [Value; 2],
}

struct Prefix<'a> {
    links: &'a SampledInputs,
    values: [Option<Value>; 256],
    first: [Option<u32>; 256],
    whole: bool,
    primitive: bool,
}

impl Prefix<'_> {
    fn write(&mut self, i: &Inst) -> Res<()> {
        let w = i.raw[0];
        let dst = i.field("VDST").ok_or_else(|| stop("PIX1 UV producer"))?;
        if dst < 2 {
            return Err(stop("PIX1 UV overwritten I/J"));
        }
        let dst = dst as usize;
        let value = match (i.name(), i.encoding().name) {
            ("V_INTERP_P1_F32" | "V_INTERP_P2_F32", "ENC_VINTRP") => {
                if !self.primitive {
                    return Err(stop("PIX1 UV primitive"));
                }
                let key = w >> 8 & 255;
                let attr = key / 4;
                if attr >= 31
                    || self.links.channels[(key / 32) as usize] & (1 << (key % 32)) == 0
                    || self.links.flat & (1 << attr) != 0
                    || attr < 16 && self.links.packed & (3 << (2 * attr)) != 0
                {
                    return Err(stop("PIX1 UV smooth FP32 link"));
                }
                let second = i.name() == "V_INTERP_P2_F32";
                if w & 255 != u32::from(second) {
                    return Err(stop("PIX1 UV center I/J"));
                }
                if !second {
                    self.first[dst] = Some(key);
                    self.values[dst] = None;
                    return Ok(());
                }
                if self.first[dst] != Some(key) {
                    return Err(stop("PIX1 UV unmatched pair"));
                }
                Value::Param(key)
            }
            ("V_MOV_B32", "ENC_VOP1") => match w & 511 {
                128 => Value::Bits(0),
                code @ 240..=248 => Value::Bits(F32_INLINE[(code - 240) as usize]),
                code @ 256..=511 => self.values[(code - 256) as usize]
                    .ok_or_else(|| stop("PIX1 UV incomplete copy"))?,
                _ => return Err(stop("PIX1 UV nonconstant or nonnormal source")),
            },
            _ => return Err(stop("PIX1 UV unsupported producer")),
        };
        self.first[dst] = None;
        self.values[dst] = Some(value);
        Ok(())
    }

    fn step(&mut self, action: Action, i: &Inst, users: u32) -> Res<()> {
        match action {
            Action::Save(_) => return Ok(()),
            Action::Whole => {
                self.whole = true;
                return Ok(());
            }
            Action::Ordinary => (),
            _ => return Err(stop("PIX1 UV sample outside whole quad")),
        }
        if pixel_primitive_mask_move(i, users) {
            self.primitive = true;
        } else if i.encoding().name == "ENC_SMEM" {
            reads::access(i)?;
        } else if matches!(i.name(), "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH")
            || scalar::decode(i).is_some_and(|d| d.writes >> 106 == 0)
        {
            return Ok(());
        } else if self.whole {
            self.write(i)?;
        } else {
            return Err(stop("PIX1 UV producer outside whole quad"));
        }
        Ok(())
    }
}

impl Plan {
    /// Use only on the same final graph as Exits and prove_live. In
    /// particular the latter checks the launch primitive's lifetime up
    /// to each M0 copy and the real issue of every scalar load.
    pub(in super::super::super) fn prove(
        graph: &Graph,
        exits: &Exits,
        options: &Options,
        links: &SampledInputs,
    ) -> Res<Self> {
        let addr = options.ps_input_addr;
        if !SampledInputs::valid(addr) || addr & 0x77 != 2 {
            return Err(stop("PIX1 UV center launch"));
        }
        let mut images = graph
            .nodes
            .iter()
            .enumerate()
            .filter(|(_, n)| n.inst.encoding().name.contains("MIMG"));
        let (first, node) = images
            .next()
            .ok_or_else(|| stop("PIX1 UV missing sample"))?;
        if graph.nodes[first..]
            .iter()
            .any(|n| n.flow.successors().any(|to| to <= first))
        {
            return Err(stop("PIX1 UV backedge"));
        }
        let mut prefix = Prefix {
            links,
            values: [None; 256],
            first: [None; 256],
            whole: false,
            primitive: false,
        };
        for (k, n) in graph.nodes[..first].iter().enumerate() {
            if n.flow != Flow::Next(k + 1) {
                return Err(stop("PIX1 UV nonuniform reach"));
            }
            prefix.step(exits.action(k), &n.inst, options.user_sgprs)?;
        }
        if !prefix.whole || exits.action(first) != Action::Ordinary {
            return Err(stop("PIX1 UV sample outside whole quad"));
        }
        let sample = &node.inst;
        if sample.name() != "IMAGE_SAMPLE" {
            return Err(stop("PIX1 UV first opcode"));
        }
        let (_, regs, _) = operands(sample, true)?;
        let [u, v] = regs.as_slice() else {
            return Err(stop("PIX1 UV coordinate layout"));
        };
        let get =
            |r: u32| prefix.values[r as usize].ok_or_else(|| stop("PIX1 UV incomplete coordinate"));
        let uv = [get(*u)?, get(*v)?];
        if !uv.iter().any(|v| matches!(v, Value::Param(_))) {
            return Err(stop("PIX1 UV no interpolated coordinate"));
        }
        let mut sites = vec![*sample];
        for (_, n) in images {
            if super::super::class(&n.inst) != 1 {
                return Err(stop("PIX1 UV later view class"));
            }
            super::super::access(&n.inst).map_err(|_| stop("PIX1 UV later implicit or invalid"))?;
            sites.push(n.inst);
        }
        Ok(Self { sites, uv })
    }

    /// Capture in uniform entry before Invocation::begin. Reuse the
    /// returned I/J bits at launch, never declare a second BaryCoordKHR.
    pub(in super::super::super) fn capture(&self, t: &mut Tx) -> Res<(Slopes<'_>, [u32; 2])> {
        if t.kat
            || t.flat_param0
            || t.implicit_sampler
            || t.barycentric
            || self
                .uv
                .iter()
                .any(|v| matches!(v, Value::Param(key) if t.flat_params & (1 << (key / 4)) != 0))
        {
            return Err(stop("PIX1 UV entry layout"));
        }
        let float = t.m.t_f32();
        let vec3 = t.m.t_vec(float, 3);
        let var = t.io_var(1, vec3, None, Some(5286));
        t.barycentric = true;
        let bary = t.m.emit(op::LOAD, vec3, &[var]);
        let ij = [1, 2].map(|k| {
            let v = t.m.emit(op::COMPOSITE_EXTRACT, float, &[bary, k]);
            t.u(v)
        });
        let lane = t.cu(0);
        let slopes = self.evaluate(t, ij, |t, key, sel| t.param(key / 4, key % 4, sel, lane));
        Ok((slopes, ij))
    }

    fn evaluate(
        &self,
        t: &mut Tx,
        [i, j]: [u32; 2],
        param: impl Fn(&mut Tx, u32, u32) -> u32,
    ) -> Slopes<'_> {
        let values = self.uv.map(|value| match value {
            Value::Bits(bits) => t.m.c_f32(bits),
            Value::Param(key) => {
                let [p0, p10, p20] = [0, 1, 2].map(|sel| param(t, key, sel));
                let first = t.fma(p10, i, p0);
                let second = t.fma(p20, j, first);
                t.f(second)
            }
        });
        let float = t.m.t_f32();
        let vec2 = t.m.t_vec(float, 2);
        let uv = t.m.emit(op::COMPOSITE_CONSTRUCT, vec2, &values);
        Slopes {
            sites: &self.sites,
            uv,
            dx: t.m.emit(207, vec2, &[uv]),
            dy: t.m.emit(208, vec2, &[uv]),
        }
    }
}
