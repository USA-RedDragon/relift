use super::{Graph, Node, Shape, WaveSize, definitions::scalar_effects, visit_loops};
use crate::{Inst, Isa};
use std::collections::BTreeMap;

mod induction;
pub mod loaded;
mod retirement;
use induction::Counter;

const STOP: &str = "loop progress unproved";
const EXEC: usize = 126;
const VCC: usize = 106;

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum Bound {
    Constant(u64),
    Loaded {
        node: usize,
        word: u8,
        signed: bool,
        start: i64,
        step: i64,
    },
}

pub fn prove(graph: &Graph, wave: WaveSize) -> Result<BTreeMap<usize, Bound>, &'static str> {
    regions(graph, wave, scalar_effects, |region| {
        region.bound().or_else(|_| {
            Region {
                dynamic_pretest: true,
                ..*region
            }
            .bound()
        })
    })
    .map_err(|_| STOP)
}

fn regions<T>(
    graph: &Graph,
    wave: WaveSize,
    effects_of: fn(&Inst, WaveSize) -> (u128, bool),
    mut check: impl FnMut(&Region<'_>) -> Result<T, &'static str>,
) -> Result<BTreeMap<usize, T>, &'static str> {
    if graph.nodes.is_empty()
        || graph.nodes.iter().any(|n| {
            n.inst.isa != Isa::Ps5
                || matches!(n.flow, super::Flow::SetPc | super::Flow::SwapPc)
                || n.flow.successors().any(|to| to >= graph.nodes.len())
        })
    {
        return Err(STOP);
    }
    let effects: Vec<_> = graph
        .nodes
        .iter()
        .map(|n| effects_of(&n.inst, wave))
        .collect();
    let mut result = Ok(BTreeMap::new());
    let shape = visit_loops(&graph.nodes, |header, owners, pred| {
        if let Ok(bounds) = &mut result {
            let region = Region {
                nodes: &graph.nodes,
                effects: &effects,
                header,
                owners,
                pred,
                wave,
                dynamic_pretest: false,
            };
            match check(&region) {
                Ok(bound) => {
                    bounds.insert(header, bound);
                }
                Err(reason) => result = Err(reason),
            }
        }
    });
    if shape == Shape::Irreducible {
        return Err(STOP);
    }
    result
}

struct Region<'a> {
    nodes: &'a [Node],
    effects: &'a [(u128, bool)],
    header: usize,
    owners: &'a [usize],
    pred: &'a [Vec<usize>],
    wave: WaveSize,
    dynamic_pretest: bool,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Value {
    Unknown,
    Input,
    First(u8),
    BelowMax(bool),
    Group,
    Next,
}
use Value::*;

#[derive(Clone, Copy, PartialEq, Eq)]
struct Facts {
    regs: [Value; 128],
    updated: bool,
    scc: Option<(bool, Bound)>,
    guard: Option<Bound>,
    remaining: Option<(usize, Bound)>,
    active: Option<retirement::ActiveGate>,
}

impl Region<'_> {
    fn inside(&self, n: usize) -> bool {
        self.owners[n] == self.header
    }

    fn bound(&self) -> Result<Bound, &'static str> {
        let mut reason = "no constant step or ANDN2";
        let mut masks = 0u128;
        for (_, node) in self
            .nodes
            .iter()
            .enumerate()
            .filter(|(n, _)| self.inside(*n))
        {
            let i = &node.inst;
            if let Some((reg, step)) = induction::step(i) {
                match self
                    .counter(reg, step)
                    .and_then(|counter| self.check(reg, Some(counter)))
                {
                    Ok(bound) => return Ok(bound),
                    Err(err) => reason = err,
                }
            }
            if self.width(i, "S_ANDN2_B32", "S_ANDN2_B64") {
                masks |= 1 << (i.raw[0] & 127);
                masks |= 1 << EXEC;
            }
        }
        while masks != 0 {
            let reg = masks.trailing_zeros() as usize;
            masks &= masks - 1;
            if self.valid(reg) {
                match self.check(reg, None) {
                    Ok(bound) => return Ok(bound),
                    Err(err) => reason = err,
                }
            }
        }
        if self.wave == WaveSize::Wave64 && matches!(self.partition(), Ok(Some(_))) {
            return Ok(self.wave_bound());
        }
        Err(reason)
    }

    fn valid(&self, reg: usize) -> bool {
        (reg <= VCC || reg == EXEC) && (self.wave == WaveSize::Wave32 || reg.is_multiple_of(2))
    }

    fn width(&self, i: &Inst, narrow: &str, wide: &str) -> bool {
        i.name()
            == if self.wave == WaveSize::Wave32 {
                narrow
            } else {
                wide
            }
    }

    fn entry_copy(&self, reg: usize) -> bool {
        if self.header == 0 || reg >= VCC {
            return false;
        }
        let mut todo: Vec<_> = self.pred[self.header]
            .iter()
            .copied()
            .filter(|&p| !self.inside(p))
            .map(|p| (p, reg))
            .collect();
        if todo.is_empty() {
            return false;
        }
        let mut seen = vec![0u128; self.nodes.len()];
        let mask = if self.wave == WaveSize::Wave32 {
            1u128
        } else {
            3
        };
        while let Some((n, mut rank)) = todo.pop() {
            if seen[n] & (1 << rank) != 0 {
                continue;
            }
            seen[n] |= 1 << rank;
            if self.inside(n) {
                return false;
            }
            let i = &self.nodes[n].inst;
            let writes = self.effects[n].0;
            if self.width(i, "S_MOV_B32", "S_MOV_B64")
                && let Some((d, s)) = i.field("SDST").zip(i.field("SSRC0"))
            {
                if (d == rank as u32 && s == 126) || (d == 126 && s == rank as u32) {
                    continue;
                }
                if d == rank as u32 && s < VCC as u32 && self.valid(s as usize) {
                    rank = s as usize;
                } else if writes & ((mask << rank) | (mask << EXEC)) != 0 {
                    return false;
                }
            } else if writes & ((mask << rank) | (mask << EXEC)) != 0 {
                return false;
            }
            if n == 0 {
                return false;
            }
            todo.extend(self.pred[n].iter().map(|&p| (p, rank)));
        }
        true
    }

    fn check(&self, reg: usize, counter: Option<Counter>) -> Result<Bound, &'static str> {
        let mut initial = Facts {
            regs: [Unknown; 128],
            updated: false,
            scc: None,
            remaining: None,
            active: None,
            guard: None,
        };
        initial.regs[reg] = Input;
        let aliased = counter.is_none() && self.entry_copy(reg);
        if aliased {
            initial.regs[EXEC] = Input;
        }
        let mut todo = vec![(self.header, initial)];
        let mut seen = vec![Vec::new(); self.nodes.len()];
        let mut result = None;
        while let Some((n, mut facts)) = todo.pop() {
            if seen[n].contains(&facts) {
                continue;
            }
            if seen[n].len() >= 16 {
                return Err("path state limit");
            }
            seen[n].push(facts);
            let i = &self.nodes[n].inst;
            let (mut writes, scc) = self.effects[n];
            let mut saved = None;
            let mut out = None;
            if counter.is_some() {
                self.retirement(&mut facts, i, writes);
            }
            if scc {
                facts.scc = None;
            }
            if let Some(counter) = counter {
                if writes & (1 << reg) != 0 {
                    if facts.updated || induction::step(i) != Some((reg, counter.step)) {
                        return Err("counter clobber or repeated step");
                    }
                    facts.updated = true;
                    out = Some((reg, Next));
                } else if i.name().starts_with("V_CMPX_") {
                    if !facts.updated
                        && counter.step == 4
                        && self.scalar_gate(n, reg)
                        && let Some((true, bound @ Bound::Constant(_))) = facts.scc
                    {
                        facts.remaining = Some((EXEC, bound));
                    } else if !facts.updated
                        && counter.step == 1
                        && (induction::strict_lane_test(i, reg) || self.scalar_gate(n, reg))
                    {
                        out = Some((EXEC, BelowMax(i.name() == "V_CMPX_LT_I32")));
                    } else if let BelowMax(signed) = facts.regs[EXEC] {
                        out = Some((EXEC, BelowMax(signed)));
                    }
                } else if i.name() == "S_MOV_B32" {
                    out = copy(i, &facts).filter(|(d, _)| *d < VCC);
                } else if i.name().starts_with("S_CMP_") {
                    facts.scc = self.compare(i, &facts, counter);
                }
            } else if self.width(i, "S_AND_SAVEEXEC_B32", "S_AND_SAVEEXEC_B64")
                && let Some((d, s)) = i.field("SDST").zip(i.field("SSRC0"))
                && d < VCC as u32
                && self.valid(d as usize)
                && self.valid(s as usize)
                && facts.regs[EXEC] == Input
                && facts.regs[s as usize] == Group
            {
                saved = Some(d as usize);
                out = Some((EXEC, Group));
            } else {
                out = self.mask(i, &mut facts)?;
            }
            if counter.is_some() && self.wave == WaveSize::Wave64 && writes & (1 << (EXEC + 1)) != 0
            {
                facts.regs[EXEC] = Unknown;
            }
            let wide = counter.is_none() && self.wave == WaveSize::Wave64;
            let before = facts.regs[reg];
            if wide {
                writes |= writes >> 1;
            }
            while writes != 0 {
                facts.regs[writes.trailing_zeros() as usize] = Unknown;
                writes &= writes - 1;
            }
            if let Some(dst) = saved {
                facts.regs[dst] = Input;
            }
            if let Some((dst, value)) = out {
                facts.regs[dst] = value;
            }
            if !matches!(facts.regs[reg], Input | Group | Next)
                || before == Next && facts.regs[reg] != Next
                || before == Group && facts.regs[reg] == Input
            {
                return Err("rank overwritten");
            }
            for (edge, to) in self.nodes[n].flow.successors().enumerate() {
                if !self.inside(to) {
                    continue;
                }
                let mut next = facts;
                let taken = edge == 0;
                match i.name() {
                    "S_CBRANCH_EXECNZ" | "S_CBRANCH_EXECZ"
                        if taken == (i.name() == "S_CBRANCH_EXECNZ")
                            && let Some(counter) = counter
                            && let BelowMax(signed) = facts.regs[EXEC] =>
                    {
                        next.guard = Some(counter.domain_visits(signed));
                    }
                    "S_CBRANCH_SCC1" | "S_CBRANCH_SCC0" => {
                        if let Some((truth, bound)) = facts.scc
                            && truth == (taken == (i.name() == "S_CBRANCH_SCC1"))
                        {
                            next.guard = Some(bound);
                        }
                    }
                    "S_CBRANCH_EXECNZ" | "S_CBRANCH_EXECZ"
                        if counter.is_none()
                            && taken == (i.name() == "S_CBRANCH_EXECNZ")
                            && facts.regs[EXEC] == Next =>
                    {
                        next.guard = Some(self.wave_bound())
                    }
                    _ => next.nonempty(i, taken),
                }
                if to != self.header {
                    todo.push((to, next));
                    continue;
                }
                if next.regs[reg] != Next || aliased && next.regs[EXEC] != Next {
                    return Err("return skips update");
                }
                let bound = next
                    .guard
                    .ok_or("return without nonwrapping compare or nonempty mask")?;
                if result.replace(bound).is_some_and(|prev| prev != bound) {
                    return Err("different exit bounds");
                }
            }
        }
        result.ok_or("no checked return")
    }

    fn wave_bound(&self) -> Bound {
        Bound::Constant(if self.wave == WaveSize::Wave32 {
            32
        } else {
            64
        })
    }

    fn unchanged_key(&self, key: u32) -> bool {
        self.nodes.iter().enumerate().all(|(n, node)| {
            let i = &node.inst;
            if !self.inside(n)
                || i.name().starts_with("S_")
                || i.name().starts_with("V_CMP")
                || i.name() == "V_READFIRSTLANE_B32"
            {
                return true;
            }
            if (i.name().contains("MOVREL") && i.name() != "V_MOVRELS_B32")
                || i.field("TFE") == Some(1)
                || i.field("LDS") == Some(1)
            {
                return false;
            }
            let Some(base) = i.field("VDST").or_else(|| i.field("VDATA")) else {
                return false;
            };
            let width = if i.field("VDATA").is_some() {
                16
            } else {
                let Some(o) = i
                    .op()
                    .operands
                    .iter()
                    .find(|o| o.output && o.field == Some("VDST"))
                else {
                    return false;
                };
                u32::from(o.bits.div_ceil(32).max(1))
            };
            !(base..base + width).contains(&key)
        })
    }

    fn first_match(&self, i: &Inst, facts: &Facts) -> Option<usize> {
        if !matches!(
            i.name(),
            "V_CMP_EQ_U32" | "V_CMP_EQ_I32" | "V_CMPX_EQ_U32" | "V_CMPX_EQ_I32"
        ) {
            return None;
        }
        let x = i.name().starts_with("V_CMPX");
        let (a, b, d) = match i.encoding().name {
            "ENC_VOPC" => (i.field("SRC0")?, 256 + i.field("VSRC1")?, VCC),
            "VOPC_VOP_SDWA_SDST_ENC"
                if i.name() == "V_CMP_EQ_U32"
                    && i.raw[1] & 0xffff_8000 == 0x0686_8000
                    && i.field("SDST")? < VCC as u32 =>
            {
                (
                    i.field("VSRC0")?,
                    256 + i.field("VSRC1")?,
                    i.field("SDST")? as usize,
                )
            }
            "ENC_VOP3" if i.raw[0] & 0xff00 == 0 && i.raw[1] >> 18 == 0 => (
                i.field("SRC0")?,
                i.field("SRC1")?,
                i.field("VDST")? as usize,
            ),
            _ => return None,
        };
        let dst = if x { EXEC } else { d };
        let same = |s: u32, v: u32| matches!(facts.regs.get(s as usize),Some(&First(key)) if v==256+u32::from(key));
        (self.valid(dst) && (same(a, b) || same(b, a))).then_some(dst)
    }

    fn mask(&self, i: &Inst, facts: &mut Facts) -> Result<Option<(usize, Value)>, &'static str> {
        let mut out = None;
        if self.width(i, "S_MOV_B32", "S_MOV_B64") {
            out = copy(i, facts).filter(|(d, _)| self.valid(*d));
        } else if self.width(i, "S_ANDN2_B32", "S_ANDN2_B64")
            && let Some((d, a, b)) = operands(i)
            && self.valid(d)
            && facts.regs[a] == Input
            && facts.regs[b] == Group
        {
            if facts.updated {
                return Err("repeated mask update");
            }
            facts.updated = true;
            facts.scc = Some((true, self.wave_bound()));
            out = Some((d, Next));
        } else if facts.regs[EXEC] == Input
            && let Some(dst) = self.first_match(i, facts)
        {
            out = Some((dst, Group));
        }
        if i.name() == "V_READFIRSTLANE_B32"
            && i.encoding().name == "ENC_VOP1"
            && (i.raw[0] & 511) >= 256
            && facts.regs[EXEC] == Input
        {
            let d = (i.raw[0] >> 17 & 255) as usize;
            if d < VCC && self.unchanged_key(i.raw[0] & 255) {
                out = Some((d, First(i.raw[0] as u8)));
            }
        }
        Ok(out)
    }
}

fn operands(i: &Inst) -> Option<(usize, usize, usize)> {
    let d = i.field("SDST")? as usize;
    let a = i.field("SSRC0")? as usize;
    let b = i.field("SSRC1")? as usize;
    (d < 128 && a < 128 && b < 128).then_some((d, a, b))
}

fn copy(i: &Inst, facts: &Facts) -> Option<(usize, Value)> {
    let d = i.field("SDST")? as usize;
    let a = i.field("SSRC0")? as usize;
    Some((d, *facts.regs.get(a)?))
}
