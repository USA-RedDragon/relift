use super::super::{EXEC_LO, VCC_LO, discard};
use super::{Flow, Graph, MaskWidth, Res, Tx, WaveSize, stop};
use crate::cfg::scalar_writes;
use std::ops::Range;

mod cohorts;
use cohorts::Cohorts;

#[cfg(test)]
mod tests;

#[derive(Clone, Copy)]
pub(super) struct Ready<'g> {
    graph: &'g Graph,
    writer: Option<usize>,
    helpers: bool,
}

impl Ready<'_> {
    pub(super) fn meet(&mut self, other: Self) {
        self.helpers &= other.helpers;
    }
}

/// Slot ownership, VM readiness, scalar
/// projection, resource authority and target formats are independent proofs.
pub(super) struct Coverage<'g> {
    graph: &'g Graph,
    helpers: Range<usize>,
    exports: Range<usize>,
    reduced: bool,
    reductions: Vec<bool>,
    restore_exec: Option<usize>,
    pub(super) control: super::image_regions::Control,
    pub(super) retirement: Option<discard::retirement::Retirement>,
    pub(super) width: MaskWidth,
    pub(super) data: Vec<Option<super::PixelMaskStep>>,
    save: usize,
    restrict: Option<usize>,
    cohorts: Option<Cohorts>,
    pub(super) checked_vote: Option<usize>,
}

#[derive(Default)]
pub(super) struct CheckedMode {
    pub(super) exit: Option<usize>,
    pub(super) retired_scalar: bool,
    pub(super) demand: bool,
    pub(super) issued: Option<usize>,
}

impl<'g> Coverage<'g> {
    pub(super) fn prove(graph: &'g Graph, wave: WaveSize) -> Res<Self> {
        Self::checked(graph, wave, CheckedMode::default())
    }

    pub(super) fn checked(graph: &'g Graph, wave: WaveSize, mode: CheckedMode) -> Res<Self> {
        Self::analyze(graph, wave, mode, false)
    }

    pub(super) fn sampled_mrt(graph: &'g Graph, wave: WaveSize) -> Res<Self> {
        Self::analyze(graph, wave, CheckedMode::default(), true)
    }

    fn analyze(graph: &'g Graph, wave: WaveSize, mode: CheckedMode, material: bool) -> Res<Self> {
        let exit = mode.exit;
        let width = MaskWidth::new(wave);
        let mut save = None;
        let mut restrict = None;
        let p: Vec<_> = graph.nodes.iter().map(|n| n.inst).collect();
        let data = super::pixel_mask_flow(&p, wave == WaveSize::Wave64);
        let null = discard::null_tail(&p);
        let cyclic = graph.shape == crate::cfg::Shape::ReducibleLoop;
        if !cyclic
            && !mode.retired_scalar
            && wave == WaveSize::Wave32
            && graph
                .nodes
                .iter()
                .any(|n| matches!(n.flow, Flow::Branch { .. } | Flow::Jump(_)))
        {
            return Err(stop("Wave32 forward branch"));
        }
        let retirement = if cyclic {
            super::loop_regions::retirement(graph, wave)?
        } else {
            None
        };
        let control = if cyclic {
            super::loop_regions::invariant_reads(graph, &p, wave, mode.issued)?;
            super::loop_regions::uniform(graph, retirement, mode.demand)?
        } else {
            super::image_regions::Control::prove(graph, null)?
        };
        if wave == WaveSize::Wave32 && control.masked.contains(&true) {
            return Err(stop("Wave32 temporary B64 mask"));
        }
        let end = null
            .unwrap_or(p.len())
            .checked_sub(1)
            .ok_or_else(|| stop("missing survivor end"))?;
        let first = p[..end]
            .iter()
            .position(|i| i.name() == "EXP")
            .ok_or_else(|| stop("missing survivor export"))?;
        if p[end].name() != "S_ENDPGM" || graph.nodes[end].flow != Flow::End {
            return Err(stop("survivor end"));
        }
        let vm = p[first..end]
            .iter()
            .position(|i| i.field("TGT") != Some(8))
            .unwrap_or(0);
        let ordered_wait = material
            && !cyclic
            && null.is_none()
            && p[..first].iter().all(|i| !i.name().contains("BRANCH"))
            && matches!(&p[first..end], [a, wait, b]
                if a.raw[0] == 0xf800_140f && wait.name() == "S_WAITCNT" && b.raw[0] == 0xf800_0811);
        for (k, i) in p[first..end].iter().enumerate() {
            if ordered_wait && k == 1 {
                continue;
            }
            if i.name() != "EXP"
                || !matches!(i.field("TGT"), Some(0..=8))
                || i.field("EN").is_none_or(|en| en == 0)
                || i.field("DONE") != Some(u32::from(first + k + 1 == end))
                || i.field("VM") != Some(u32::from(k == vm))
            {
                return Err(stop("coverage survivor export controls"));
            }
        }
        let mut saved = None;
        let mut expanded = None;
        let mut restored = None;
        let mut reduction = None;
        let mut reductions = vec![false; p.len()];
        let mut terminal = false;
        let mut restore_exec = None;
        for (k, i) in p[..first].iter().enumerate() {
            let name = i.name();
            let src = i.field("SSRC0");
            let dst = i.field("SDST");
            let whole = expanded.is_some() && restored.is_none();
            if super::dpp::present(i) {
                if !whole
                    || terminal
                    || control.masked[k]
                    || super::loop_regions::includes(retirement, k)
                {
                    return Err(stop("DPP requires full WQM"));
                }
                super::dpp::effect(i, width)?;
                continue;
            }
            if super::loop_regions::includes(retirement, k) {
                if restored.is_none() || reduction.is_some() || terminal {
                    return Err(stop("image loop retirement needs exact coverage"));
                }
                continue;
            }
            if control.masked[k] {
                if !whole
                    || terminal
                    || reduction.is_some()
                    || matches!(name, "S_MOV_B64" | "S_AND_SAVEEXEC_B64") && dst == saved
                {
                    return Err(stop("image temporary mask outside WQM or saved alias"));
                }
                continue;
            }
            match graph.nodes[k].flow {
                Flow::Next(n) if n == k + 1 => (),
                Flow::Branch { taken, .. } if exit == Some(k) => {
                    if Some(taken) != null || restored != k.checked_sub(1) || reduction.is_some() {
                        return Err(stop("checked image null requires exact restore"));
                    }
                    terminal = true;
                    continue;
                }
                Flow::Branch { taken, fallthrough }
                    if name == "S_CBRANCH_SCC0"
                        && Some(taken) == null
                        && fallthrough == k + 1
                        && reduction == k.checked_sub(1)
                        && k != 0 =>
                {
                    terminal = true;
                    continue;
                }
                Flow::Branch { .. } | Flow::Jump(_)
                    if whole
                        && !terminal
                        && reduction.is_none()
                        && matches!(name, "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") =>
                {
                    continue;
                }
                _ => return Err(stop("coverage needs uniform straight-line control")),
            }
            match name {
                n if (n == width.mov || n == width.saveexec)
                    && src == Some(EXEC_LO)
                    && saved.is_none()
                    && dst.is_some_and(|r| width.valid(r)) =>
                {
                    saved = dst;
                    save = Some(k);
                }
                n if n == width.wqm
                    && dst == Some(EXEC_LO)
                    && saved.is_some()
                    && expanded.is_none()
                    && (src == Some(EXEC_LO) || src == saved) =>
                {
                    expanded = Some(k + 1)
                }
                n if n == width.mov && dst == Some(EXEC_LO) && src == saved && whole => {
                    restored = Some(k)
                }
                n if n == width.andn2 && whole && dst == saved && src == saved => {
                    if control.guarded[k]
                        || !i
                            .field("SSRC1")
                            .is_some_and(|r| width.valid(r) && Some(r) != saved)
                    {
                        return Err(stop("coverage conditional or aliased reduction"));
                    }
                    reductions[k] = true;
                    reduction = Some(k);
                }
                "S_CMP_EQ_U32" | "S_CMP_LG_U32" if whole && !terminal => (),
                _ if let Some(step) = data[k] => {
                    if !whole
                        || terminal
                        || reduction.is_some()
                        || saved.is_some_and(|r| step.writes() & (width.bits << r) != 0)
                    {
                        return Err(stop("mask data outside full WQM or saved alias"));
                    }
                }
                "S_QUADMASK_B32" | "S_QUADMASK_B64" => {
                    if !whole
                        || control.guarded[k]
                        || (name == "S_QUADMASK_B64") != (width.bits == 3)
                        || !dst.is_some_and(|r| width.valid(r))
                        || dst == saved
                        || !(src == saved || src == Some(EXEC_LO))
                    {
                        return Err(stop("packed quad mask requires wave observation"));
                    }
                }
                n if n.starts_with("V_CMPX_") || n == width.saveexec => {
                    if n == width.saveexec {
                        if src != Some(VCC_LO)
                            || !dst.is_some_and(|r| width.valid(r) && r < VCC_LO)
                            || dst == saved
                        {
                            return Err(stop("image SAVEEXEC source or temporary"));
                        }
                        restrict = Some(k);
                    }
                    let tail = p.get(k + 1..k + 3);
                    if !whole
                        || reduction.is_some()
                        || !matches!(tail, Some([mov, restore])
                        if mov.name() == "V_MOV_B32" && mov.encoding().name == "ENC_VOP1"
                            && restore.name() == width.mov && restore.field("SDST") == Some(EXEC_LO)
                            && restore.field("SSRC0") == saved)
                    {
                        return Err(stop(&format!(
                            "image {n} needs masked move then exact restore"
                        )));
                    }
                    restore_exec = Some(k + 2);
                }
                n if whole && !terminal && super::image_forms::sampled(n) => (),
                "S_NOP" | "S_INST_PREFETCH" | "S_WAITCNT" => (),
                _ if name.starts_with("V_")
                    && !name.starts_with("V_CMPX")
                    && !name.contains("LANE")
                    || !terminal && i.encoding().name == "ENC_SMEM" && name.contains("LOAD")
                    || name == "S_MOV_B32"
                    || super::scalar::decode(i).is_some() =>
                {
                    let written = super::scalar::decode(i)
                        .map_or_else(|| scalar_writes(i, wave), |alu| alu.writes);
                    if written & (width.bits << EXEC_LO) != 0
                        || saved.is_some_and(|r| written & (width.bits << r) != 0)
                    {
                        return Err(stop("coverage EXEC or saved pair clobbered"));
                    }
                }
                _ => return Err(stop("coverage unsupported mask, derivative or effect")),
            }
        }
        if retirement.is_some() && (null.is_some() || reduction.is_some()) {
            return Err(stop("image loop retirement with discard"));
        }
        if terminal != null.is_some() {
            return Err(stop("coverage unmatched null tail"));
        }
        let begin = expanded.ok_or_else(|| stop("coverage missing WQM"))?;
        let restore = restored.ok_or_else(|| stop("coverage missing exact restore"))?;
        Ok(Self {
            graph,
            helpers: begin..restore,
            exports: first..end,
            reduced: reduction.is_some(),
            reductions,
            restore_exec,
            control,
            retirement,
            width,
            data,
            save: save.ok_or_else(|| stop("coverage missing EXEC save"))?,
            restrict,
            cohorts: None,
            checked_vote: exit.filter(|&k| p[k].name().starts_with("S_CBRANCH_VCC")),
        })
    }

    /// A branch disables the global mask walk, and exact cohorts have no
    /// global walk. Restart at each uninterrupted, unguarded vector run.
    /// With OR as the sole scalar instruction, the only possible origins
    /// are comparisons and previously proved ORs. Facts still kills SCC
    /// and both scalar words; images checks both helper histories.
    pub(super) fn local_mask_or(&mut self) {
        if self.width.bits != 3
            || self.graph.shape != crate::cfg::Shape::Acyclic
            || self.control.masked.contains(&true)
            || !self.graph.nodes.iter().any(|n| n.inst.name() == "S_OR_B64")
        {
            return;
        }
        let changing = self
            .cohorts
            .as_ref()
            .is_some_and(|c| c.projected.contains(&true));
        let mut run = Vec::new();
        for site in self.helpers.clone().chain([self.helpers.end]) {
            let i = self.graph.nodes[site].inst;
            let stable = self
                .cohorts
                .as_ref()
                .is_none_or(|c| !c.projected[site] && (c.whole[site] || !changing));
            if site != self.helpers.end
                && stable
                && !self.control.guarded[site]
                && self.data[site].is_none()
                && (i.name().starts_with("V_") && !i.name().starts_with("V_CMPX_")
                    || matches!(i.name(), "S_OR_B64" | "S_NOP" | "S_WAITCNT"))
            {
                run.push(i);
                continue;
            }
            if run.iter().any(|inst| inst.name() == "S_OR_B64") {
                let steps = super::pixel_mask_flow(&run, true);
                self.data[site - run.len()..site].copy_from_slice(&steps);
            }
            run.clear();
            if self.reductions[site] {
                break;
            }
        }
    }

    pub(super) fn discards(&self) -> bool {
        self.reduced
    }

    pub(super) fn predicate(&self, site: usize) -> Option<u32> {
        self.reductions[site].then(|| self.graph.nodes[site].inst.raw[0] >> 8 & 255)
    }

    pub(super) fn emit_mask(&self, t: &mut Tx, site: usize) -> bool {
        let i = &self.graph.nodes[site].inst;
        if matches!(i.name(), "S_QUADMASK_B32" | "S_QUADMASK_B64") {
            return true;
        }
        if !self.reduced {
            return false;
        }
        let saved = self.graph.nodes[self.save].inst.raw[0] >> 16 & 127;
        if site == self.save {
            let live = t.cu(1);
            t.set_sreg(saved, live);
        } else if let Some(mask) = self.predicate(site) {
            let before = t.sreg(saved);
            let retire = t.sreg(mask);
            let zero = t.cu(0);
            let killed = t.nz(retire);
            let after = t.sel(killed, zero, before);
            t.set_sreg(saved, after);
        } else if site == self.helpers.end {
            let live = t.sreg(saved);
            t.set_sreg(EXEC_LO, live);
        } else {
            return false;
        }
        true
    }

    pub(super) fn projected(&self, site: usize) -> bool {
        if let Some(c) = &self.cohorts {
            return c.projected[site];
        }
        site == self.save || site + 1 == self.helpers.start || site == self.helpers.end
    }

    pub(super) fn transition(&self, site: usize) -> bool {
        self.cohorts.is_some() && self.projected(site)
    }

    pub(super) fn restricts(&self, site: usize) -> bool {
        self.restrict == Some(site)
    }

    pub(super) fn restores_projection(&self, site: usize) -> bool {
        self.restore_exec == Some(site)
    }

    pub(super) fn ready(&self, site: usize, inputs: &[Ready<'g>]) -> Res<Ready<'g>> {
        if !self.helpers.contains(&site)
            || inputs
                .iter()
                .any(|r| !std::ptr::eq(self.graph, r.graph) || r.writer.is_some_and(|w| w >= site))
        {
            return Err(stop("coverage helper cohort or writer order"));
        }
        let helpers =
            self.cohorts.as_ref().is_none_or(|c| c.whole[site]) && inputs.iter().all(|r| r.helpers);
        Ok(Ready {
            graph: self.graph,
            writer: Some(site),
            helpers,
        })
    }

    pub(super) fn position(&self) -> Ready<'g> {
        Ready {
            graph: self.graph,
            writer: None,
            helpers: true,
        }
    }

    /// The caller supplies every current vector input, after wait and component checks.
    pub(super) fn writer(&self, site: usize, inputs: &[Ready<'g>]) -> Res<Ready<'g>> {
        let token = self.ready(site, inputs)?;
        let i = &self.graph.nodes[site].inst;
        if super::dpp::present(i) && !token.helpers {
            return Err(stop("DPP undefined helpers"));
        }
        let name = i.name();
        if !name.starts_with("V_") || name.starts_with("V_CMP") {
            return Err(stop("coverage expected helper writer"));
        }
        Ok(token)
    }

    /// This token proves helper provenance only. Facts checks VM completion.
    pub(super) fn sample(&self, site: usize, coords: &[Ready<'g>]) -> Res<Ready<'g>> {
        let token = self.ready(site, coords)?;
        let i = &self.graph.nodes[site].inst;
        let count = super::image_forms::decode(i)?.regs.len();
        let gather_lz = i.field("DIM") == Some(1)
            && matches!(
                i.name(),
                "IMAGE_GATHER4_LZ"
                    | "IMAGE_GATHER4_LZ_O"
                    | "IMAGE_GATHER4_C_LZ"
                    | "IMAGE_GATHER4_C_LZ_O"
            );
        if !token.helpers && !gather_lz && super::image_forms::explicit(i).is_err() {
            return Err(stop("implicit derivatives with undefined helpers"));
        }
        if coords.len() != count {
            return Err(stop("coverage missing helper coordinates"));
        }
        Ok(token)
    }

    pub(super) fn commit(&self, site: usize) -> Res<()> {
        if !self.exports.contains(&site) || self.graph.nodes[site].inst.name() != "EXP" {
            return Err(stop("coverage not a survivor export"));
        }
        Ok(())
    }

    pub(super) fn needs_kill(&self, site: usize) -> bool {
        self.reduced && site == self.exports.start
    }

    /// Emit in program order before each survivor export, never in the null arm.
    pub(super) fn guard_export(&self, t: &mut Tx, site: usize) -> Res<()> {
        self.commit(site)?;
        if self.needs_kill(site) {
            discard::kill_inactive(t);
        }
        Ok(())
    }
}
