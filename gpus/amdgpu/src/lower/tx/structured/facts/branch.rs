use super::super::predicates::{self, Output};
use super::super::readcheck::coverage::{Effect, effect};
use super::{Facts, Flow, Graph, Inst, MaskWidth, Options, Res, stop};

const VCC: u32 = 106;
const EXEC: u32 = 126;

/// A uniform predicate is either empty or contains every entry lane. Only
/// a live predicate in Facts::masks may use that bit. The separate subset
/// fact allows a varying vote to skip a region with no effects on false lanes.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Votes {
    uniform: u128,
    subset: bool,
    /// QUADMASK preserves emptiness, never the positions of the set bits.
    packed_vote: bool,
}

impl Votes {
    pub(super) const ENTRY: Self = Self {
        uniform: 1 << EXEC,
        subset: false,
        packed_vote: false,
    };

    pub(super) fn meet(&mut self, other: Self) {
        self.uniform &= other.uniform;
        self.subset &= other.subset;
        self.packed_vote &= other.packed_vote;
    }

    pub(super) fn set(&mut self, r: u32, uniform: bool) {
        self.uniform = (self.uniform & !(1 << r)) | (u128::from(uniform) << r);
        if r == VCC {
            self.packed_vote = false;
        }
        if r == VCC || r == EXEC {
            self.subset = false;
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Op {
    Copy,
    Select,
    And,
    AndNot,
    Save,
    Packed,
}

fn operation(i: &Inst) -> Option<Op> {
    Some(match i.name() {
        "S_MOV_B64" => Op::Copy,
        "S_CSELECT_B64" => Op::Select,
        "S_AND_B64" => Op::And,
        "S_ANDN2_B64" => Op::AndNot,
        "S_AND_SAVEEXEC_B64" => Op::Save,
        "S_QUADMASK_B64" => Op::Packed,
        _ => return None,
    })
}

fn vote(i: &Inst) -> Option<u32> {
    match i.name() {
        "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => Some(VCC),
        "S_CBRANCH_EXECZ" => Some(EXEC),
        _ => None,
    }
}

pub(in super::super) fn writes(graph: &Graph, n: usize, wide: bool) -> Res<Option<u128>> {
    let node = &graph.nodes[n];
    let i = &node.inst;
    if i.name() == super::firstlane::NAME {
        return Ok(Some(1 << super::firstlane::destination(i)?));
    }
    if vote(i).is_some() {
        if !matches!(node.flow, Flow::Branch { taken, .. } if taken > n) {
            return Err(stop(&format!("checked backward {}", i.name())));
        }
        return Ok(Some(0));
    }
    if i.name().starts_with("V_CMPX_") {
        return Ok(Some(0));
    }
    if i.name().starts_with("V_CMP_") {
        let width = MaskWidth::from_wide(wide);
        if let Some(cmp) = predicates::decode(i, width)?
            && let Output::Mask(d) = cmp.output
        {
            return Ok(Some(width.bits << d));
        }
        return Err(stop(&format!("checked predicate {}", i.name())));
    }
    let Some(op) = operation(i) else {
        return Ok(None);
    };
    if !wide {
        return Ok(None);
    }
    let d = i.raw[0] >> 16 & 127;
    if MaskWidth::from_wide(true).valid(d) || d == EXEC && matches!(op, Op::And | Op::AndNot) {
        return Ok(Some(3 << d));
    }
    Err(stop(&format!("checked mask destination {}", i.name())))
}

/// For both polarities a false local bit can disagree with a nonempty
/// wave vote only on an inactive lane. The whole difference between edges
/// must be a forward sequence of EXEC-predicated VGPR writes, not even a wait.
fn inactive_arm(graph: &Graph, n: usize) -> bool {
    let Flow::Branch { taken, fallthrough } = graph.nodes[n].flow else {
        return false;
    };
    fallthrough == n + 1
        && taken > fallthrough
        && graph.nodes[fallthrough..taken].iter().all(|node| {
            let i = &node.inst;
            i.name() == "S_NOP"
                || i.name() == "V_MOV_B32" && i.encoding().name == "ENC_VOP1"
                || super::super::pixel_empty_exec_alu(i)
        })
}

impl Facts {
    pub(super) fn mask_input(&self, r: u32) -> Option<bool> {
        match r {
            128 => Some(true),
            EXEC => Some(self.votes.uniform & (1 << EXEC) != 0),
            0..=VCC if self.masks & (1 << r) != 0 => Some(self.votes.uniform & (1 << r) != 0),
            _ => None,
        }
    }

    fn check_vote(&self, graph: &Graph, n: usize, r: u32, options: &Options) -> Res<()> {
        let node = &graph.nodes[n];
        let uniform = self.mask_input(r);
        let witnessed = r == VCC && self.votes.packed_vote || uniform == Some(true);
        let covered = uniform.is_some() && (r == EXEC || self.votes.subset);
        if !(witnessed || covered && inactive_arm(graph, n)) {
            let name = node.inst.name();
            self.read_arm(graph, n, options)
                .map_err(|why| stop(&format!("checked wave vote {name}: {why}")))?;
        }
        Ok(())
    }

    fn compare(&mut self, i: &Inst, options: &Options) -> Res<()> {
        let reject = || stop(&format!("checked comparison {}", i.name()));
        let width = MaskWidth::from_wide(options.wave64);
        let cmp = predicates::decode(i, width)?.ok_or_else(reject)?;
        for &src in &cmp.words {
            self.source(src)?;
        }
        let uniform = self.mask_input(EXEC) == Some(true) && cmp.words.iter().all(|&r| r < 256);
        match cmp.output {
            Output::Exec => {
                self.full = false;
                self.votes.set(EXEC, uniform);
            }
            Output::Mask(d) => {
                let written = width.bits << d;
                if written & (self.pending | (1 << options.user_sgprs)) != 0
                    || options.wave64 && cmp.words.iter().any(|&r| r == d || r == d + 1)
                {
                    return Err(reject());
                }
                self.scalar &= !written;
                self.masks |= 1 << d;
                self.coverage &= !(1 << d);
                self.votes.set(d, uniform);
            }
            _ => return Err(reject()),
        }
        Ok(())
    }

    fn mask(&mut self, i: &Inst, options: &Options, op: Op) -> Res<()> {
        let [w, ..] = i.raw;
        let d = w >> 16 & 127;
        let a = w & 255;
        let b = match op {
            Op::Save => EXEC,
            Op::Packed | Op::Copy => a,
            _ => w >> 8 & 255,
        };
        let reject = || stop(&format!("checked mask operands {}", i.name()));
        let left = self.mask_input(a);
        let right = self.mask_input(b);
        if !matches!(op, Op::Save | Op::Packed)
            && d < VCC
            && (a == 128 || left.is_none())
            && (b == 128 || right.is_none())
            && !matches!(a, VCC | EXEC)
            && !matches!(b, VCC | EXEC)
        {
            super::super::readcheck::scalar::writes(i)?;
            return self.step(i, options, true, false, true);
        }
        let written = 3u128 << d;
        if self.whole
            || written & (self.pending | (1 << options.user_sgprs)) != 0
            || op == Op::Select && !self.scc
            || d == EXEC && a != EXEC
        {
            return Err(reject());
        }
        let (Some(left), Some(right)) = (left, right) else {
            return Err(reject());
        };
        let uniform = left && right;
        if op == Op::Save {
            if d >= VCC || !self.full {
                return Err(reject());
            }
            self.copy_mask(d, EXEC, options, false)?;
            self.votes.set(d, true);
        } else if d != EXEC {
            self.scalar &= !written;
            self.coverage &= !(1 << d);
            self.masks &= !(1 << d);
            if op != Op::Packed {
                self.masks |= 1 << d;
            }
            self.votes.set(d, uniform);
            if op == Op::Packed && d == VCC {
                self.votes.packed_vote = uniform;
            }
        }
        if op == Op::Save || d == EXEC {
            self.full = false;
            self.votes.set(EXEC, uniform);
            self.votes.subset = op == Op::Save && a == VCC || op == Op::And && b == VCC;
        }
        if !matches!(op, Op::Copy | Op::Select) {
            self.scc = uniform;
        }
        Ok(())
    }

    pub(super) fn checked_step(&mut self, graph: &Graph, n: usize, options: &Options) -> Res<()> {
        let i = &graph.nodes[n].inst;
        if i.name() == super::firstlane::NAME {
            return self.first_lane(i, options);
        }
        if let Some(r) = vote(i) {
            return self.check_vote(graph, n, r, options);
        }
        if i.name().starts_with("V_CMP_") || i.name().starts_with("V_CMPX_") {
            return self.compare(i, options);
        }
        match effect(i) {
            Some(Effect::Whole) if !self.full => return Err(stop("checked WQM reduced EXEC")),
            Some(Effect::Save(d)) => self.votes.set(d, self.full),
            Some(Effect::Restore(_)) => {
                if self.whole {
                    self.masks &= self.coverage;
                }
                self.votes.set(EXEC, true);
            }
            None if options.wave64
                && let Some(op) = operation(i) =>
            {
                return self.mask(i, options, op);
            }
            _ => (),
        }
        self.step(i, options, true, false, true)
    }
}
