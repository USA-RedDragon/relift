use super::{MaskWidth, Tx, op, predicates, scalar};
use crate::Inst;
use crate::cfg::{WaveSize, is_branch, scalar_writes};

#[cfg(test)]
mod tests;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Action {
    Copy,
    Not,
    Logic(u16, bool, bool),
    Quad,
    Packed,
}

/// Only a lane predicate or a proved quad predicate has a projected value.
/// Packed temporaries have no representation, including in the scalar snapshot.
#[derive(Clone, Copy)]
pub struct PixelMaskStep {
    action: Action,
    pub dst: u32,
    pub words: u32,
    pub(crate) sources: [u32; 2],
    pub(crate) changes_scc: bool,
}

impl PixelMaskStep {
    pub fn quad(self) -> bool {
        self.action == Action::Quad
    }

    pub(super) fn projected(self) -> bool {
        self.action != Action::Packed
    }

    pub(super) fn writes(self) -> u128 {
        ((1 << self.words) - 1) << self.dst
    }

    pub(super) fn emit(self, t: &mut Tx) {
        if !self.projected() {
            return;
        }
        let a = t.sreg(self.sources[0]);
        let a = t.opk(op::BITWISE_AND, a, 1);
        let result = match self.action {
            Action::Copy => a,
            Action::Not => t.opk(op::BITWISE_XOR, a, 1),
            Action::Logic(opcode, inverse_b, inverse_result) => {
                let b = t.sreg(self.sources[1]);
                let b = t.opk(op::BITWISE_AND, b, 1);
                let b = if inverse_b {
                    t.opk(op::BITWISE_XOR, b, 1)
                } else {
                    b
                };
                let v = t.op(opcode, a, b);
                if inverse_result {
                    t.opk(op::BITWISE_XOR, v, 1)
                } else {
                    v
                }
            }
            Action::Quad => {
                let mut any = t.quad_broadcast(a, 0);
                for lane in 1..4 {
                    let bit = t.quad_broadcast(a, lane);
                    any = t.op(op::BITWISE_OR, any, bit);
                }
                any
            }
            Action::Packed => return,
        };
        t.set_sreg(self.dst, result);
        if self.words == 2 {
            let zero = t.cu(0);
            t.set_sreg(self.dst + 1, zero);
        }
    }
}

#[derive(Default)]
struct Origins {
    predicates: u128,
    packed: u128,
}

impl Origins {
    fn transfer(&self, i: &Inst, width: MaskWidth) -> Option<PixelMaskStep> {
        let name = i.name();
        let (stem, bits) = name.rsplit_once('_')?;
        let words = match bits {
            "B64" if width.bits == 3 => 2,
            "B32" => 1,
            "U32" | "I32" if stem == "S_BFE" => 1,
            _ => return None,
        };
        let dst = i.field("SDST")?;
        let a = i.field("SSRC0")?;
        if a >= 108 || dst >= 108 || words == 2 && (!width.valid(dst) || !width.valid(a)) {
            return None;
        }
        let step = |action, b, words, changes_scc| PixelMaskStep {
            action,
            dst,
            words,
            sources: [a, b],
            changes_scc,
        };
        let full = words == width.bits.count_ones();
        let local = full && self.predicates & (1 << a) != 0;
        let tracked = |r: u32| {
            let span = ((1 << words) - 1) << r;
            (self.packed
                | self.predicates
                | if width.bits == 3 {
                    self.predicates << 1
                } else {
                    0
                })
                & span
                == span
        };
        if !tracked(a) {
            return None;
        }
        let mut b = a;
        let action = match stem {
            "S_MOV" => Action::Copy,
            "S_NOT" => Action::Not,
            "S_WQM" => Action::Quad,
            "S_QUADMASK" => Action::Packed,
            "S_BCNT0_I32" | "S_BCNT1_I32" | "S_FF0_I32" | "S_FF1_I32" => {
                return Some(step(Action::Packed, a, 1, !stem.starts_with("S_FF")));
            }
            "S_BFE" | "S_LSHL" | "S_LSHR" | "S_ASHR" => {
                if !matches!(i.field("SSRC1"), Some(128..=208 | 255)) {
                    return None;
                }
                Action::Packed
            }
            _ => {
                b = i.field("SSRC1")?;
                if b >= 108 || words == 2 && !width.valid(b) || !tracked(b) {
                    return None;
                }
                let opcode = match stem {
                    "S_AND" | "S_ANDN2" | "S_NAND" => op::BITWISE_AND,
                    "S_OR" | "S_ORN2" | "S_NOR" => op::BITWISE_OR,
                    "S_XOR" | "S_XNOR" => op::BITWISE_XOR,
                    _ => return None,
                };
                if self.predicates & (1 << b) == 0 {
                    Action::Packed
                } else {
                    Action::Logic(
                        opcode,
                        stem.ends_with("N2"),
                        matches!(stem, "S_NAND" | "S_NOR" | "S_XNOR"),
                    )
                }
            }
        };
        Some(step(
            if local { action } else { Action::Packed },
            b,
            words,
            stem != "S_MOV",
        ))
    }
}

/// Compare bits are defined independently in a full helper cohort. A fresh
/// cohort is required after every join; branch projection precedes this pass.
pub fn pixel_mask_flow(program: &[Inst], wide: bool) -> Vec<Option<PixelMaskStep>> {
    let width = MaskWidth::from_wide(wide);
    let wave = if wide {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let mut origins = Origins::default();
    let mut flow = vec![None; program.len()];
    if program.iter().any(|i| is_branch(i.name())) {
        return flow;
    }
    for (k, i) in program.iter().enumerate() {
        let cmp = if i.name().starts_with("V_CMP_") {
            predicates::decode(i, width)
                .ok()
                .flatten()
                .and_then(|e| match e.output {
                    predicates::Output::Mask(d) => Some(d),
                    _ => None,
                })
        } else {
            None
        };
        let step = origins.transfer(i, width);
        let writes = if let Some(d) = cmp {
            width.bits << d
        } else if let Some(s) = step {
            s.writes()
        } else if let Some(data) = scalar::decode(i) {
            data.writes
        } else {
            scalar_writes(i, wave)
        };
        origins.predicates &= !width.clobbered(writes);
        origins.packed &= !writes;
        if let Some(d) = cmp {
            origins.predicates |= 1 << d;
        } else if let Some(s) = step {
            if s.projected() {
                origins.predicates |= 1 << s.dst;
            } else {
                origins.packed |= writes;
            }
            flow[k] = Some(s);
        }
    }
    flow
}
