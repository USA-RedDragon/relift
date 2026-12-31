//! PIX1 control annotations on the final graph. These do not authorize an
//! instruction. Facts must prove draw-uniform SCC for Select, track each
//! mask as a mask (never ordinary scalar data), invalidate mask-generated
//! SCC, and prove readiness and issue on every incoming path. The original
//! graph stays intact for regions::build, including crossing forward edges.
use super::super::super::{EXEC_LO, VCC_LO, discard};
use super::super::{
    Flow, Graph, MaskWidth, Res, Tx, WaveSize, image_forms, pixel_empty_exec_alu, scalar, stop,
};
use crate::Inst;
use crate::cfg::{Node, scalar_writes};

#[cfg(test)]
mod tests;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(in super::super) enum Action {
    Ordinary,
    Save(u32),
    Whole,
    Reduce { dst: u32, live: u32, remove: u32 },
    Restore(u32),
    Narrow(u32),
    Select,
    Fixed(bool),
    Exit(u32),
    Quiet,
}

pub(in super::super) struct Exits<'a> {
    graph: &'a Graph,
    actions: Vec<Action>,
    kill: Option<usize>,
}

fn local(i: &Inst) -> bool {
    i.name() == "S_NOP"
        || i.name() == "V_MOV_B32" && i.encoding().name == "ENC_VOP1"
        || pixel_empty_exec_alu(i)
}

/// Follow DONE successors in the reachable graph, not physical export order.
fn disabled_after_done(nodes: &[Node]) -> bool {
    let mut pending: Vec<_> = nodes
        .iter()
        .filter(|n| n.inst.name() == "EXP" && n.inst.field("DONE") == Some(1))
        .flat_map(|n| n.flow.successors())
        .collect();
    let mut visited = vec![false; nodes.len()];
    while let Some(k) = pending.pop() {
        if std::mem::replace(&mut visited[k], true) {
            continue;
        }
        let n = &nodes[k];
        if n.inst.name() == "EXP" && n.inst.field("EN") == Some(0) {
            return true;
        }
        pending.extend(n.flow.successors());
    }
    false
}

/// The target, not its lexical predecessor, must perform any required clear.
fn quiet(nodes: &[Node], width: MaskWidth, execz: bool) -> bool {
    const DISABLED_MRTZ: u32 = 0xf800_1880;
    let mut clear = false;
    let mut null = false;
    for node in nodes {
        let i = &node.inst;
        match i.name() {
            "S_ENDPGM" => return node.flow == Flow::End && (clear || null || execz),
            "S_NOP" | "S_WAITCNT" => (),
            name if name == width.mov
                && !null
                && i.field("SDST") == Some(EXEC_LO)
                && i.field("SSRC0") == Some(128) =>
            {
                clear = true
            }
            "EXP"
                if !null
                    && i.field("EN") == Some(0)
                    && i.field("DONE") == Some(1)
                    && i.field("VM") == Some(1)
                    && (i.field("TGT") == Some(9)
                        || clear && (i.field("TGT") == Some(0) || i.raw[0] == DISABLED_MRTZ)) =>
            {
                null = true
            }
            _ => return false,
        }
    }
    false
}

fn vote(nodes: &[Node], entries: &[bool], k: usize, target: usize, subset: bool) -> Res<Action> {
    let name = nodes[k].inst.name();
    if target <= k || entries[k..target].contains(&true) {
        return Err(stop("PIX1 vote entry or backedge"));
    }
    if name.starts_with("S_CBRANCH_VCC") && !subset {
        return Err(stop("PIX1 wave vote can affect active pixel"));
    }
    if !nodes[k + 1..target].iter().all(|n| local(&n.inst)) {
        return Err(stop("PIX1 empty skip effect"));
    }
    Ok(Action::Fixed(name.ends_with("NZ")))
}

#[derive(Default)]
struct Coverage {
    saved: Option<u32>,
    whole: bool,
    exact: bool,
    reduced: bool,
    temporary: Option<u32>,
}

impl Coverage {
    fn step(&mut self, i: &Inst, wave: WaveSize) -> Res<Action> {
        let w = MaskWidth::new(wave);
        let name = i.name();
        let d = i.raw[0] >> 16 & 127;
        let a = i.raw[0] & 255;
        let b = i.raw[0] >> 8 & 255;
        let valid = |r| w.valid(r) && r < VCC_LO;
        if let Some(temp) = self.temporary {
            if name == w.mov && d == EXEC_LO && a == temp {
                self.temporary = None;
                return Ok(Action::Restore(temp));
            }
            if !local(i) {
                return Err(stop("PIX1 temporary EXEC effect or restore"));
            }
            return Ok(Action::Ordinary);
        }
        if (name == w.mov || name == w.saveexec) && a == EXEC_LO && valid(d) && self.saved.is_none()
        {
            self.saved = Some(d);
            return Ok(Action::Save(d));
        }
        if name == w.wqm
            && d == EXEC_LO
            && (a == EXEC_LO || Some(a) == self.saved)
            && self.saved.is_some()
            && !self.whole
            && !self.reduced
            && !self.exact
        {
            self.whole = true;
            return Ok(Action::Whole);
        }
        if name == w.saveexec && a == VCC_LO && valid(d) && self.saved != Some(d) {
            self.temporary = Some(d);
            return Ok(Action::Narrow(d));
        }
        if name == w.andn2 && a == EXEC_LO && self.saved.is_none() && w.valid(d) && w.valid(b) {
            self.saved = Some(d);
            self.reduced = true;
            return Ok(Action::Reduce {
                dst: d,
                live: EXEC_LO,
                remove: b,
            });
        }
        if name == w.andn2
            && Some(a) == self.saved
            && (d == a || d == EXEC_LO)
            && !self.exact
            && w.valid(b)
            && a != b
        {
            self.reduced = true;
            if d == EXEC_LO {
                self.exact = true;
                self.whole = false;
            }
            return Ok(Action::Reduce {
                dst: d,
                live: a,
                remove: b,
            });
        }
        if name == w.mov && d == EXEC_LO {
            if self.saved != Some(a) || self.exact {
                return Err(stop("PIX1 exact restore"));
            }
            self.whole = false;
            self.exact = true;
            return Ok(Action::Restore(a));
        }
        if name.starts_with("S_WQM_")
            || name.contains("SAVEEXEC")
            || name.starts_with("V_CMPX_")
            || matches!(name, "S_MOV_B32" | "S_MOV_B64") && a == EXEC_LO
        {
            return Err(stop("PIX1 EXEC width or source"));
        }
        if !image_forms::sampled(name)
            && !name.starts_with("BUFFER_LOAD_")
            && !name.starts_with("TBUFFER_LOAD_")
        {
            let writes = scalar::decode(i).map_or_else(|| scalar_writes(i, wave), |op| op.writes);
            if writes & (3u128 << EXEC_LO) != 0
                || self.saved.is_some_and(|r| writes & (w.bits << r) != 0)
            {
                return Err(stop("PIX1 coverage alias or unknown writes"));
            }
        }
        Ok(Action::Ordinary)
    }
}

impl<'a> Exits<'a> {
    pub(in super::super) fn prove(graph: &'a Graph, wave: WaveSize) -> Res<Self> {
        let nodes = &graph.nodes;
        let width = MaskWidth::new(wave);
        let end = nodes
            .iter()
            .position(|n| n.flow == Flow::End)
            .ok_or_else(|| stop("PIX1 missing end"))?;
        let first = nodes[..end]
            .iter()
            .position(|n| n.inst.name() == "EXP")
            .ok_or_else(|| stop("PIX1 missing color"))?;
        if !super::mrt::terminal(&nodes[first..end]) {
            if disabled_after_done(nodes) {
                return Err(stop(
                    "PIX1 final color sequence: disabled export after DONE",
                ));
            }
            return Err(stop("PIX1 final color sequence"));
        }
        let mut entries = vec![false; nodes.len()];
        let mut actions = vec![Action::Ordinary; nodes.len()];
        actions[end + 1..].fill(Action::Quiet);
        for (k, n) in nodes[..first].iter().enumerate() {
            match n.flow {
                Flow::Branch { taken, fallthrough }
                    if fallthrough == k + 1 && taken < nodes.len() =>
                {
                    entries[taken] = true
                }
                Flow::Jump(t) if t <= first => entries[t] = true,
                Flow::Next(t) if t == k + 1 => (),
                _ => return Err(stop("PIX1 invalid control")),
            }
        }
        let mut coverage = Coverage::default();
        let mut phases = vec![0usize; first + 1];
        let mut phase = 0;
        let mut reduction = None;
        let mut retired = false;
        let mut captured = false;
        for (k, n) in nodes[..first].iter().enumerate() {
            phases[k] = phase;
            if entries[k] {
                reduction = None;
            }
            let name = n.inst.name();
            if captured && retired {
                if n.flow.successors().any(|t| t <= k) {
                    return Err(stop("PIX1 loop after entry reduction exit"));
                }
                if !coverage.exact
                    && (super::reads::handles(&n.inst) || n.inst.encoding().name.contains("MIMG"))
                {
                    return Err(stop("PIX1 issue before entry reduction restore"));
                }
            }
            let action = match n.flow {
                Flow::Branch { taken, .. } if taken >= end => {
                    let execz = name == "S_CBRANCH_EXECZ";
                    if !quiet(&nodes[taken..], width, execz) {
                        return Err(stop("PIX1 quiet target"));
                    }
                    let live = match name {
                        "S_CBRANCH_SCC0" => {
                            reduction.ok_or_else(|| stop("PIX1 exit condition lacks reduction"))?
                        }
                        "S_CBRANCH_EXECZ" if coverage.exact => EXEC_LO,
                        _ => return Err(stop("PIX1 exit condition requires exact coverage")),
                    };
                    if coverage.temporary.is_some() {
                        return Err(stop("PIX1 temporary EXEC exit"));
                    }
                    retired = true;
                    Action::Exit(live)
                }
                Flow::Branch { taken, .. } if taken <= first => match name {
                    "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" | "S_CBRANCH_VCCZ"
                    | "S_CBRANCH_VCCNZ" => {
                        vote(nodes, &entries, k, taken, coverage.temporary.is_some())?
                    }
                    "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" if coverage.temporary.is_none() => {
                        Action::Select
                    }
                    _ => return Err(stop("PIX1 unproved scalar or wave branch")),
                },
                Flow::Jump(_) if coverage.temporary.is_none() => Action::Ordinary,
                Flow::Next(_) => coverage.step(&n.inst, wave)?,
                _ => return Err(stop("PIX1 control enters export or temporary mask")),
            };
            captured |= matches!(action, Action::Reduce { live: EXEC_LO, .. });
            reduction = match action {
                Action::Reduce { dst, .. } => Some(dst),
                Action::Restore(_) => reduction,
                Action::Ordinary if local(&n.inst) || name == "S_WAITCNT" => reduction,
                _ => None,
            };
            if matches!(
                action,
                Action::Save(_)
                    | Action::Whole
                    | Action::Restore(_)
                    | Action::Narrow(_)
                    | Action::Reduce { dst: EXEC_LO, .. }
                    | Action::Reduce { live: EXEC_LO, .. }
            ) {
                phase += 1;
            }
            actions[k] = action;
        }
        phases[first] = phase;
        for (k, n) in nodes[..first].iter().enumerate() {
            if let Flow::Branch { taken: t, .. } | Flow::Jump(t) = n.flow
                && t <= first
                && phases[k] != phases[t]
            {
                return Err(stop("PIX1 coverage bypass"));
            }
        }
        if coverage.temporary.is_some() || (coverage.whole || coverage.reduced) && !coverage.exact {
            return Err(stop("PIX1 missing exact restore"));
        }
        Ok(Self {
            graph,
            actions,
            kill: (retired || coverage.reduced).then_some(first),
        })
    }

    pub(in super::super) fn action(&self, k: usize) -> Action {
        self.actions[k]
    }

    pub(in super::super) fn kill_before(&self, k: usize) -> bool {
        self.kill == Some(k)
    }

    /// Only consume after Facts has proved mask provenance and all uses of
    /// SCC. No scalar value or SCC is synthesized from a lane-local mask.
    pub(in super::super) fn emit_mask(&self, t: &mut Tx, k: usize) -> bool {
        match self.action(k) {
            Action::Save(r) => {
                let exec = t.sreg(EXEC_LO);
                t.set_sreg(r, exec);
            }
            Action::Whole => {
                let one = t.cu(1);
                t.set_sreg(EXEC_LO, one);
            }
            Action::Reduce { dst, live, remove } => {
                let before = t.sreg(live);
                let mask = t.sreg(remove);
                let killed = t.nz(mask);
                let zero = t.cu(0);
                let after = t.sel(killed, zero, before);
                t.set_sreg(dst, after);
            }
            Action::Restore(r) => {
                let mask = t.sreg(r);
                t.set_sreg(EXEC_LO, mask);
            }
            Action::Narrow(r) => {
                let exec = t.sreg(EXEC_LO);
                let mask = t.sreg(VCC_LO);
                let enabled = t.nz(mask);
                let zero = t.cu(0);
                let subset = t.sel(enabled, exec, zero);
                t.set_sreg(r, exec);
                t.set_sreg(EXEC_LO, subset);
            }
            Action::Quiet => (),
            _ => return false,
        }
        true
    }

    /// P only. A surviving invocation must witness each required scalar
    /// operation and any fault it can raise, even under empty temporary EXEC.
    /// This is not authority to read: health and ranges remain independent.
    pub(in super::super) fn scalar_issue(
        &self,
        t: &mut Tx,
        issue: u32,
        real: u32,
        representative: bool,
    ) -> Res<u32> {
        if !representative {
            return Err(stop("PIX1 scalar issue lacks surviving representative"));
        }
        let allowed = t.ld(issue);
        let enabled = t.nz(allowed);
        Ok(t.and_b(real, enabled))
    }

    /// Use at the original regions::Tail::Select. `issue` is a private
    /// u32 initialized to one. Only actual exits monotonically restrict it,
    /// never a temporary EXEC. P scalar issue needs a surviving representative
    /// proving the same operation and report. Q needs separate peer proof.
    pub(in super::super) fn condition(&self, t: &mut Tx, k: usize, issue: u32) -> Res<u32> {
        match self.action(k) {
            Action::Select => t.branch_cond(&self.graph.nodes[k].inst),
            Action::Fixed(taken) => Ok(t.m.c_bool(taken)),
            Action::Exit(r) => {
                let live = t.sreg(r);
                let enabled = t.nz(live);
                let previous = t.ld(issue);
                let zero = t.cu(0);
                let now = t.sel(enabled, previous, zero);
                t.st(issue, now);
                Ok(t.m.c_bool(false))
            }
            _ => Err(stop("PIX1 missing branch proof")),
        }
    }

    /// After the final peer, with a real-invocation fault reporter. The
    /// outer wrapper still owns reporting on paths without retirement.
    pub(in super::super) fn guard_export(
        &self,
        t: &mut Tx,
        k: usize,
        report: impl FnOnce(&mut Tx, u32),
        fault: u32,
    ) -> Res<()> {
        if !self.kill_before(k) {
            return Err(stop("PIX1 nonterminal kill"));
        }
        report(t, fault);
        discard::kill_inactive(t);
        Ok(())
    }
}
