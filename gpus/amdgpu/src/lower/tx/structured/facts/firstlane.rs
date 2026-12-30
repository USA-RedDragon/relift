use super::super::Tx;
use super::{Facts, Graph, Inst, Options, Res, stop};
use crate::cfg::{Shape, WaveSize, first_key};

pub(in super::super) const NAME: &str = "V_READFIRSTLANE_B32";

pub(in super::super) fn screen(graph: &Graph, wide: bool) -> Res<()> {
    if !graph.nodes.iter().any(|node| node.inst.name() == NAME) {
        return Ok(());
    }
    if graph.shape != Shape::Acyclic {
        let wave = if wide {
            WaveSize::Wave64
        } else {
            WaveSize::Wave32
        };
        if !first_key::prove(graph, wave).is_empty() {
            return Err(stop("first lane partition replay unproved"));
        }
    }
    for pair in graph.nodes.windows(2) {
        let prev = &pair[0].inst;
        let read = &pair[1].inst;
        if read.name() != NAME || read.encoding().name != "ENC_VOP1" {
            continue;
        }
        let src = Some(read.raw[0] & 255);
        match prev.name() {
            "V_INTERP_MOV_F32" if prev.field("VDST") == src => {
                return Err(stop("first lane flat primitive scope unproved"));
            }
            n if n.starts_with("BUFFER_LOAD") && prev.field("VDATA") == src
                || n.starts_with("GLOBAL_LOAD") && prev.field("VDST") == src =>
            {
                return Err(stop("first lane vector load equality unproved"));
            }
            _ => (),
        }
    }
    Ok(())
}

pub(super) fn destination(i: &Inst) -> Res<u32> {
    if i.encoding().name != "ENC_VOP1" || i.raw[0] & 256 == 0 {
        return Err(stop("first lane encoding"));
    }
    let d = i.raw[0] >> 17 & 255;
    if d >= 106 {
        return Err(stop("first lane destination"));
    }
    Ok(d)
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Equal(pub(super) [u128; 2]);

impl Equal {
    pub(super) fn set(&mut self, dst: usize, equal: bool) {
        let bit = 1u128 << (dst % 128);
        let half = &mut self.0[dst / 128];
        *half = (*half & !bit) | if equal { bit } else { 0 };
    }
}

impl Facts {
    /// Every entry pixel must have the same bits, not merely the pixels
    /// still present after a miss. A full EXEC copy of a proved scalar or
    /// another such VGPR preserves this invariant. Partial writes kill it.
    pub(super) fn equal_copy(&self, src: u32) -> bool {
        let v = (src & 255) as usize;
        self.full && !self.whole && (src < 256 || self.equal.0[v / 128] & (1 << (v % 128)) != 0)
    }

    pub(super) fn first_lane(&mut self, i: &Inst, options: &Options) -> Res<()> {
        let d = destination(i)?;
        if d == options.user_sgprs {
            return Err(stop("first lane destination overlaps launch word"));
        }
        if self.pending & (1 << d) != 0 {
            return Err(stop("first lane pending destination"));
        }
        if self.whole {
            return Err(stop("checked WQM peer V_READFIRSTLANE_B32"));
        }
        if !self.full {
            return Err(stop("first lane reduced or empty EXEC"));
        }
        let src = i.raw[0] & 511;
        self.source(src)
            .map_err(|_| stop("first lane undefined or pending source"))?;
        if !self.equal_copy(src) {
            return Err(stop("first lane varying or unproved source"));
        }
        self.define_scalar(1 << d, options)
    }
}

/// No ballot or subgroup read: a miss may change the first surviving
/// invocation but cannot change this word. Empty attempts publish nothing.
pub(in super::super) fn emit(t: &mut Tx, i: &Inst) -> Res<()> {
    let d = destination(i)?;
    let zero = t.cu(0);
    let word = t.vreg(i.raw[0] & 255, zero);
    t.set_sreg(d, word);
    Ok(())
}
