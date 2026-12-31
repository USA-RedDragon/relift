//! For a single VGPR, bit p says every lane selected by scalar pair p:p+1
//! has a full definition. Bit 126 describes current EXEC. A second set
//! tracks copies still equal to EXEC, including copies made before the
//! defining write. Never promote a partial write or a physical lane read.

use super::{Access, Inst, OrdinaryGraph, RegisterAccess, Scalar, Scc, Vector, Verdict};
use std::collections::BTreeMap;

const EXEC: u128 = 1 << 126;

#[derive(Clone, Copy, Default)]
struct Masks {
    covered: u128,
    copies: u128,
}

impl Masks {
    fn merge(self, slot: &mut Option<Self>) {
        if let Some(old) = slot {
            old.covered &= self.covered;
            old.copies &= self.copies;
        } else {
            *slot = Some(self);
        }
    }

    fn define(&mut self) {
        self.covered |= self.copies | EXEC;
    }

    fn update(&mut self, i: &Inst, row: &RegisterAccess) {
        let before = self.covered;
        for &reg in &row.write {
            if let Scalar(n) = reg {
                let bit = 1u128 << n;
                let survives = !(bit | (bit >> 1));
                self.covered &= survives;
                self.copies &= survives;
            }
        }
        let src = i.field("SSRC0");
        let name = i.name();
        let mov = name == "S_MOV_B64";
        let save = matches!(name, "S_AND_SAVEEXEC_B64" | "S_OR_SAVEEXEC_B64");
        let changes = row.write.contains(&Scalar(126)) || row.write.contains(&Scalar(127));
        if changes {
            self.copies = 0;
            let subset = name.starts_with("V_CMPX_")
                || name == "S_AND_SAVEEXEC_B64"
                || (name == "S_AND_B64" && (src == Some(126) || i.field("SSRC1") == Some(126)));
            if subset && before & EXEC != 0 {
                self.covered |= EXEC;
            }
            if mov && let Some(pair @ 0..=106) = src {
                let bit = 1u128 << pair;
                self.copies |= bit;
                if before & bit != 0 {
                    self.covered |= EXEC;
                }
            }
        }
        if (save || (mov && src == Some(126)))
            && let Some(pair @ 0..=106) = i.field("SDST")
            && row.write.contains(&Scalar(pair))
            && row.write.contains(&Scalar(pair + 1))
        {
            let bit = 1u128 << pair;
            if before & EXEC != 0 {
                self.covered |= bit;
            }
            if !changes {
                self.copies |= bit;
            }
        }
    }
}

/// Split by the current SCC, not by lexical branch or instruction address.
/// Any observed SCC write sends the merged predecessor to both outcomes.
fn covered(graph: &OrdinaryGraph<'_>, rows: &[RegisterAccess], widths: &[u8], v: u32) -> Vec<bool> {
    let nodes = &graph.graph().nodes;
    let mut pending = vec![[None; 2]; nodes.len()];
    pending[0] = [Some(Masks::default()); 2];
    let mut result = Vec::with_capacity(nodes.len());
    for (at, node) in nodes.iter().enumerate() {
        let incoming = pending[at];
        let row = &rows[at];
        let name = node.inst.name();
        result.push(
            name != "V_READLANE_B32"
                && incoming.iter().any(Option::is_some)
                && incoming.iter().flatten().all(|m| m.covered & EXEC != 0),
        );
        for (scc, state) in incoming.into_iter().enumerate() {
            let Some(mut state) = state else { continue };
            if widths[at] == 15 && name != "V_WRITELANE_B32" && row.write.contains(&Vector(v)) {
                state.define();
            }
            state.update(&node.inst, row);
            for (edge, to) in node.flow.successors().enumerate() {
                let taken = match name {
                    "S_CBRANCH_SCC0" => scc == 0,
                    "S_CBRANCH_SCC1" => scc == 1,
                    _ => edge == 0,
                };
                if taken != (edge == 0) {
                    continue;
                }
                let mut out = state;
                if matches!(name, "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ")
                    && (edge == 0) == (name == "S_CBRANCH_EXECZ")
                {
                    out.define();
                }
                if row.write.contains(&Scc) {
                    for slot in &mut pending[to] {
                        out.merge(slot);
                    }
                } else {
                    out.merge(&mut pending[to][scc]);
                }
            }
        }
    }
    result
}

pub(super) fn refine(
    graph: &OrdinaryGraph<'_>,
    rows: &[RegisterAccess],
    widths: &[u8],
    report: &mut [Access],
) {
    let mut uses = BTreeMap::<u32, Vec<&mut Access>>::new();
    for site in report {
        if let Vector(v) = site.register
            && matches!(site.verdict, Verdict::Entry(_))
        {
            uses.entry(v).or_default().push(site);
        }
    }
    for (v, sites) in uses {
        let active = covered(graph, rows, widths, v);
        for site in sites {
            if let Ok(at) = graph.map().binary_search(&site.word)
                && active[at]
            {
                site.verdict = site.empty_first.unwrap_or(Verdict::Proven);
            }
        }
    }
}
