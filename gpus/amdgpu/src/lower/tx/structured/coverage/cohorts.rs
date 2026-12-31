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
    fn mask(self, r: u32) -> Option<bool> {
        if r >= 128 || (self.exact | self.whole) & (1 << r) == 0 {
            return None;
        }
        Some(self.whole & (1 << r) != 0)
    }

    fn assign(&mut self, dst: u32, whole: bool) {
        self.exact &= !(1 << dst);
        self.whole &= !(1 << dst);
        if whole {
            self.whole |= 1 << dst;
        } else {
            self.exact |= 1 << dst;
        }
    }

    fn transfer(&mut self, i: &crate::Inst, width: MaskWidth, wave: WaveSize) -> Res<bool> {
        let name = i.name();
        if matches!(name, "S_WQM_B32" | "S_WQM_B64") && name != width.wqm {
            return Err(stop("wrong WQM width"));
        }
        let dst = i.raw[0] >> 16 & 127;
        let src = i.raw[0] & 255;
        let second = i.raw[0] >> 8 & 255;
        let [and, or] = if width.bits == 3 {
            ["S_AND_B64", "S_OR_B64"]
        } else {
            ["S_AND_B32", "S_OR_B32"]
        };
        let logic = name == and || name == or;
        if (name == width.mov || logic) && (dst == EXEC_LO || self.mask(src).is_some())
            || name == width.wqm
            || name == width.saveexec
        {
            if dst != EXEC_LO && !width.valid(dst) || name == width.saveexec && dst == EXEC_LO {
                return Err(stop("invalid saved cohort"));
            }
            let a = self
                .mask(src)
                .ok_or_else(|| stop("unproved saved cohort"))?;
            if name == width.saveexec {
                let exec = self
                    .mask(EXEC_LO)
                    .ok_or_else(|| stop("ambiguous saved EXEC"))?;
                self.assign(dst, exec);
                self.assign(EXEC_LO, exec && a);
            } else if logic {
                let b = self
                    .mask(second)
                    .ok_or_else(|| stop("unproved cohort operand"))?;
                self.assign(dst, if name == and { a && b } else { a || b });
            } else {
                self.assign(dst, name == width.wqm || a);
            }
            return Ok(true);
        }
        if super::super::dpp::present(i) {
            if self.whole & (1 << EXEC_LO) == 0 {
                return Err(stop("DPP requires full WQM"));
            }
            super::super::dpp::effect(i, width)?;
            return Ok(false);
        }
        if name.starts_with("V_CMPX")
            || name.contains("LANE")
            || name.starts_with("S_QUADMASK")
            || name.contains("SAVEEXEC")
        {
            return Err(stop("cohort lane effect"));
        }
        let writes = if image_forms::sampled(name)
            || name == "EXP"
            || name == "S_ENDPGM"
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
        Self::checked_cohorts(graph, wave, None)
    }

    pub(in super::super) fn checked_cohorts(
        graph: &'g Graph,
        wave: WaveSize,
        issued: Option<usize>,
    ) -> Res<Self> {
        let width = MaskWidth::new(wave);
        let nodes = &graph.nodes;
        let count = nodes.len();
        let cyclic = graph.shape == crate::cfg::Shape::ReducibleLoop;
        let control = if cyclic {
            let program: Vec<_> = nodes.iter().map(|n| n.inst).collect();
            super::super::loop_regions::invariant_reads(graph, &program, wave, issued)?;
            super::super::loop_regions::uniform(graph, None, false)?
        } else {
            Control::cohorts(graph)?
        };
        if control.masked.contains(&true) {
            return Err(stop("temporary EXEC inside changing cohorts"));
        }
        let first = nodes
            .iter()
            .position(|n| n.inst.name() == "EXP")
            .ok_or_else(|| stop("cohort export"))?;
        if nodes[count - 1].inst.name() != "S_ENDPGM"
            || nodes[first..count - 1]
                .iter()
                .any(|n| n.inst.name() != "EXP")
        {
            return Err(stop("cohort export tail"));
        }
        let mut incoming = vec![None; count];
        incoming[0] = Some(State {
            exact: 1 << EXEC_LO,
            whole: 0,
        });
        let mut whole = vec![false; count];
        let mut projected = vec![false; count];
        for (site, node) in nodes.iter().enumerate() {
            let mut state = incoming[site].ok_or_else(|| stop("unreachable cohort"))?;
            whole[site] = state.whole & (1 << EXEC_LO) != 0;
            if state.exact & (1 << EXEC_LO) == 0 && (!whole[site] || site >= first) {
                return Err(stop("ambiguous cohort or nonexact export"));
            }
            projected[site] = state.transfer(&node.inst, width, wave)?;
            if cyclic && projected[site] {
                return Err(stop("cyclic cohort transition"));
            }
            for to in node.flow.successors() {
                if cyclic && to <= site {
                    continue;
                }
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
            checked_vote: None,
        })
    }
}
