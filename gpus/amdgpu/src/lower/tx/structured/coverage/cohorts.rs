use super::super::{image_forms, image_regions::Control, scalar};
use super::{Coverage, EXEC_LO, Graph, MaskWidth, Res, WaveSize, scalar_writes, stop};

pub(super) struct Cohorts {
    pub(super) whole: Vec<bool>,
    pub(super) projected: Vec<bool>,
}

/// The two sets are disjoint. A bit represents a mask register, not a lane.
/// At a join retain only equal reaching definitions on every incoming edge.
#[derive(Clone, Copy)]
struct State {
    exact: u128,
    whole: u128,
}

impl State {
    fn transfer(&mut self, i: &crate::Inst, width: MaskWidth, wave: WaveSize) -> Res<bool> {
        let name = i.name();
        if matches!(name, "S_WQM_B32" | "S_WQM_B64") && name != width.wqm {
            return Err(stop("wrong WQM width"));
        }
        if name == width.mov || name == width.wqm || name == width.saveexec {
            let dst = i.raw[0] >> 16 & 127;
            let src = i.raw[0] & 255;
            let saved = src < 108 && (self.exact | self.whole) & (1 << src) != 0;
            if src == EXEC_LO || dst == EXEC_LO || name != width.mov || saved {
                if !(src == EXEC_LO || saved) || !(dst == EXEC_LO || width.valid(dst))
                    || name == width.saveexec && (src != EXEC_LO || dst == EXEC_LO)
                {
                    return Err(stop("unproved saved cohort"));
                }
                let whole = name == width.wqm || self.whole & (1 << src) != 0;
                self.exact &= !(1 << dst);
                self.whole &= !(1 << dst);
                if whole {
                    self.whole |= 1 << dst;
                } else {
                    self.exact |= 1 << dst;
                }
                return Ok(true);
            }
        }
        if super::super::dpp::present(i) {
            if self.whole & (1 << EXEC_LO) == 0 {
                return Err(stop("DPP requires full WQM"));
            }
            super::super::dpp::effect(i, width)?;
            return Ok(false);
        }
        if name.starts_with("V_CMPX") || name.contains("LANE")
            || name.starts_with("S_QUADMASK") || name.contains("SAVEEXEC")
        {
            return Err(stop("cohort lane effect"));
        }
        let writes = if image_forms::sampled(name) || name == "EXP" || name == "S_ENDPGM"
            || name == "S_MOV_B32" && i.field("SDST") == Some(124)
        {
            0
        } else if let Some(alu) = scalar::decode(i) {
            alu.writes
        } else {
            scalar_writes(i, wave)
        };
        if writes & (3 << EXEC_LO) != 0 {
            return Err(stop("cohort EXEC effect"));
        }
        let invalid = width.clobbered(writes);
        self.exact &= !invalid;
        self.whole &= !invalid;
        Ok(false)
    }
}

impl<'g> Coverage<'g> {
    pub(in super::super) fn cohorts(graph: &'g Graph, wave: WaveSize) -> Res<Self> {
        let width = MaskWidth::new(wave);
        let nodes = &graph.nodes;
        let count = nodes.len();
        let control = Control::prove(graph, None)?;
        if control.masked.contains(&true) {
            return Err(stop("temporary EXEC inside changing cohorts"));
        }
        let first = nodes.iter().position(|n| n.inst.name() == "EXP").ok_or_else(|| stop("cohort export"))?;
        if nodes[count - 1].inst.name() != "S_ENDPGM"
            || nodes[first..count - 1].iter().any(|n| n.inst.name() != "EXP")
        {
            return Err(stop("cohort export tail"));
        }
        let mut incoming = vec![None; count];
        incoming[0] = Some(State { exact: 1 << EXEC_LO, whole: 0 });
        let mut whole = vec![false; count];
        let mut projected = vec![false; count];
        for (site, node) in nodes.iter().enumerate() {
            let mut state = incoming[site].ok_or_else(|| stop("unreachable cohort"))?;
            whole[site] = state.whole & (1 << EXEC_LO) != 0;
            if state.exact & (1 << EXEC_LO) == 0 && (!whole[site] || site >= first) {
                return Err(stop("ambiguous cohort or nonexact export"));
            }
            projected[site] = state.transfer(&node.inst, width, wave)?;
            for to in node.flow.successors() {
                if to <= site {
                    return Err(stop("cyclic cohort transition"));
                }
                let prior = incoming[to].get_or_insert(state);
                prior.whole &= state.whole;
                prior.exact &= state.exact;
            }
        }
        Ok(Self {
            graph,
            helpers: 0..first,
            exports: first..count - 1,
            reduced: false,
            reductions: vec![false; count],
            restore_exec: None,
            control,
            retirement: None,
            width,
            data: vec![None; count],
            save: first,
            restrict: None,
            cohorts: Some(Cohorts { whole, projected }),
        })
    }
}
