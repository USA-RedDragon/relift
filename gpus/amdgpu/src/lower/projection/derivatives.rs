use super::{EXEC_LO, State, VCC_LO};
use crate::{
    Inst, Isa,
    cfg::{Flow, Graph, WaveSize},
    ps5,
};
use std::collections::BTreeSet;

const STOP: &str = "divergent derivative";

#[derive(Clone, Copy, PartialEq, Eq)]
struct Quad {
    scalar: State,
    defined: [u64; 4],
}

/// Dense sites safe for unchanged implicit LOD, assuming full helper quads at
/// entry, uniform user SGPRs and the first `helper_vgprs` defined on helpers.
/// The caller still proves progress, waits, interpolation and read-only bindings.
/// Even invariant coordinates need a preheader gradient lowering if control splits.
pub fn prove_pixel_derivatives(
    graph: &Graph,
    wave: WaveSize,
    users: u32,
    helper_vgprs: u32,
) -> Result<BTreeSet<usize>, &'static str> {
    if graph.nodes.is_empty() || users > VCC_LO || helper_vgprs > 256 {
        return Err(STOP);
    }
    let mut entry = Quad {
        scalar: State {
            uniform: (1 << users) - 1,
            masks: 1 << EXEC_LO,
            scc: false,
            wide: wave == WaveSize::Wave64,
        },
        defined: [0; 4],
    };
    for r in 0..helper_vgprs {
        entry.define(r).ok_or(STOP)?;
    }
    let mut incoming = vec![None; graph.nodes.len()];
    incoming[0] = Some(entry);
    let mut pending = vec![0];
    let mut sites = BTreeSet::new();
    while let Some(k) = pending.pop() {
        let node = &graph.nodes[k];
        let mut quad = incoming[k].ok_or(STOP)?;
        let i = &node.inst;
        if i.isa != Isa::Ps5 {
            return Err(STOP);
        }
        match (node.flow, i.name()) {
            (Flow::End, "S_ENDPGM") | (Flow::Jump(_), "S_BRANCH") => (),
            (Flow::Branch { .. }, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") if quad.scalar.scc => (),
            (Flow::Next(_), "IMAGE_SAMPLE" | "IMAGE_SAMPLE_B") => {
                quad.sample(i).ok_or(STOP)?;
                sites.insert(k);
            }
            (Flow::Next(_), _) => quad.step(i).ok_or(STOP)?,
            _ => return Err(STOP),
        }
        for to in node.flow.successors() {
            let slot = incoming.get_mut(to).ok_or(STOP)?;
            let mut next = quad;
            if let Some(prev) = *slot {
                next.scalar.uniform &= prev.scalar.uniform;
                next.scalar.masks &= prev.scalar.masks;
                next.scalar.scc &= prev.scalar.scc;
                for (word, mask) in next.defined.iter_mut().zip(prev.defined) {
                    *word &= mask;
                }
                if next == prev {
                    continue;
                }
            }
            *slot = Some(next);
            pending.push(to);
        }
    }
    if incoming.contains(&None) {
        return Err(STOP);
    }
    Ok(sites)
}

impl Quad {
    fn define(&mut self, r: u32) -> Option<()> {
        *self.defined.get_mut((r / 64) as usize)? |= 1 << (r % 64);
        Some(())
    }

    fn require(&self, r: u32) -> Option<()> {
        (self.defined.get((r / 64) as usize)? & (1 << (r % 64)) != 0).then_some(())
    }

    fn sample(&mut self, i: &Inst) -> Option<()> {
        let count = match i.op().opcode {
            160 if ps5::sample_160(&i.raw) && !ps5::sample_160_a16(&i.raw) => {
                match i.field("DIM")? {
                    1 => 2,
                    5 => 3,
                    _ => return None,
                }
            }
            165 if ps5::sample_165(&i.raw) => 3,
            _ => return None,
        };
        for (shift, len) in [(16, 8), (21, 4)] {
            let base = 4 * ((i.raw[1] >> shift) & 31u32);
            if base + len > VCC_LO
                || !(base..base + len).all(|r| self.scalar.uniform & (1 << r) != 0)
            {
                return None;
            }
        }
        let base = i.raw[1] & 255;
        for k in 0..count {
            let r = match k {
                1 => i.field("VADDRA"),
                2 => i.field("VADDRB"),
                _ => None,
            };
            self.require(r.unwrap_or(base + k))?;
        }
        let dst = i.raw[1] >> 8 & 255;
        for n in 0..(i.raw[0] & 0xf00).count_ones() {
            self.define(dst + n)?;
        }
        Some(())
    }

    fn step(&mut self, i: &Inst) -> Option<()> {
        match i.encoding().name {
            "ENC_EXP" if i.field("TGT")? <= 7 => Some(()),
            "ENC_SOPP" | "ENC_SMEM" => self.scalar.step(i),
            "ENC_SOP1" | "SOP1_INST_LITERAL" | "ENC_SOP2" | "SOP2_INST_LITERAL" | "ENC_SOPC"
            | "SOPC_INST_LITERAL" => {
                if i.name().contains("EXEC") || i.field("SDST").is_some_and(|d| d >= EXEC_LO) {
                    return None;
                }
                self.scalar.step(i)
            }
            "ENC_VOP1" | "VOP1_INST_LITERAL" | "ENC_VOP2" | "VOP2_INST_LITERAL" | "ENC_VOPC" => {
                let cmp = matches!(i.name(), "V_CMP_EQ_U32" | "V_CMP_EQ_F32");
                if !cmp
                    && !matches!(
                        i.name(),
                        "V_MOV_B32" | "V_ADD_F32" | "V_MUL_F32" | "V_SUB_F32"
                    )
                {
                    return None;
                }
                self.scalar.step(i)?;
                let src = i.field("SRC0")?;
                if src >= 256 {
                    self.require(src - 256)?;
                }
                if let Some(r) = i.field("VSRC1") {
                    self.require(r)?;
                }
                if !cmp {
                    self.define(i.field("VDST")?)?;
                }
                Some(())
            }
            _ => None,
        }
    }
}
