use super::super::discard;
use super::{Body, Flow, Graph, Plan, Res, Tx, stop};

#[derive(Default)]
pub(super) struct Control {
    pub(super) guarded: Vec<bool>,
    pub(super) masked: Vec<bool>,
}

impl Control {
    pub(super) fn prove(graph: &Graph, null: Option<usize>) -> Res<Self> {
        let nodes = &graph.nodes;
        let mut guarded = vec![false; nodes.len()];
        let mut masked = vec![false; nodes.len()];
        let mut stack = Vec::new();
        let mut test = false;
        let mut mask = None;
        for (k, node) in nodes.iter().enumerate() {
            while stack.last() == Some(&k) {
                if mask.is_some() || node.inst.name().starts_with("V_CMPX_") {
                    return Err(stop("image branch enters temporary EXEC"));
                }
                stack.pop();
                test = false;
            }
            let i = &node.inst;
            let name = i.name();
            let end = stack.last().copied().unwrap_or(nodes.len());
            guarded[k] = !stack.is_empty();
            if let Some(d) = mask {
                masked[k] = true;
                if i.raw[0] == 0xbefe_0400 | d {
                    mask = None;
                } else if !(name == "S_NOP" || name.starts_with("V_") && !name.starts_with("V_CMP")
                    && !name.starts_with("V_INTERP_") && !name.contains("LANE") && !name.contains("CNDMASK")
                    && !i.encoding().name.contains("DPP")) {
                    return Err(stop("image masked arm effect"));
                }
                continue;
            }
            match node.flow {
                Flow::Branch { taken, .. } if Some(taken) == null && !guarded[k] => continue,
                Flow::Branch { taken, fallthrough } => {
                    if !matches!(name, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") || !test {
                        return Err(stop("image branch lacks draw-uniform condition"));
                    }
                    if fallthrough != k + 1 || taken <= k + 1 || taken > end || stack.len() >= 64 {
                        return Err(stop("image crossing, deep or backward region"));
                    }
                    stack.push(taken);
                    test = false;
                    continue;
                }
                Flow::Jump(join) if name == "S_BRANCH" => {
                    if stack.pop() != Some(k + 1) || join <= k + 1
                        || join > stack.last().copied().unwrap_or(nodes.len())
                    {
                        return Err(stop("image alternative edge"));
                    }
                    stack.push(join);
                    test = false;
                    continue;
                }
                Flow::Next(next) if next == k + 1 => (),
                Flow::End if !guarded[k] => (),
                _ => return Err(stop("image unresolved edge or early end")),
            }
            if matches!(name, "V_CMPX_LT_F32" | "V_CMPX_GT_F32") {
                if k > 0 && nodes[k - 1].inst.name() != "S_MOV_B64"
                    && nodes.iter().all(|n| matches!(n.flow, Flow::Next(_) | Flow::End))
                {
                    continue;
                }
                let Some(prev) = k.checked_sub(1).map(|j| &nodes[j].inst) else {
                    return Err(stop("image missing temporary EXEC"));
                };
                if prev.name() != "S_MOV_B64" || prev.field("SSRC0") != Some(126)
                    || !matches!(prev.field("SDST"), Some(0..=104)) || i.encoding().name != "ENC_VOPC"
                    || guarded[k - 1] != guarded[k]
                {
                    return Err(stop("image unproved temporary EXEC"));
                }
                mask = prev.field("SDST");
                masked[k - 1..=k].fill(true);
                test = false;
                continue;
            }
            if matches!(name, "S_CMP_EQ_U32" | "S_CMP_LG_U32") {
                test = matches!(i.field("SSRC0"), Some(0..=105))
                    && matches!(i.field("SSRC1"), Some(128..=208 | 255));
            } else if !(name.starts_with("V_") || matches!(name, "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH")
                || i.encoding().name == "ENC_SMEM") {
                test = false;
            }
        }
        if mask.is_some() || !stack.is_empty() {
            return Err(stop("image incomplete mask or region"));
        }
        for (k, node) in nodes.iter().enumerate() {
            if guarded[k] && !masked[k] && matches!(node.inst.name(), "S_WQM_B64" | "S_MOV_B64" | "S_MOV_B32" | "EXP") {
                return Err(stop("image arm coverage or primitive change"));
            }
        }
        Ok(Self { guarded, masked })
    }
}

#[derive(Default)]
pub(super) struct Bindings {
    sites: Vec<(usize, usize)>,
    count: usize,
}

impl Bindings {
    pub(super) fn schedule(graph: &Graph, plan: &Plan) -> Res<Self> {
        let mut next = 0;
        for step in &plan.root {
            let Body::Nodes(nodes) = &step.body else {
                return Err(stop("image loop"));
            };
            for &k in nodes {
                if k != next {
                    return Err(stop("image schedule order"));
                }
                next += 1;
            }
        }
        if next != graph.nodes.len() || !plan.loops.is_empty() {
            return Err(stop("image incomplete schedule"));
        }
        Ok(Self::default())
    }

    pub(super) fn sample(
        &mut self,
        site: usize,
        source: [u32; 2],
        images: &[[u32; 2]],
        guarded: bool,
    ) -> Res<()> {
        let slot = if guarded {
            images[..self.count]
                .iter()
                .position(|&pair| pair == source)
                .ok_or_else(|| stop("image arm needs earlier unconditional binding"))?
        } else {
            let slot = self.count;
            if images.get(slot) != Some(&source) {
                return Err(stop("image frozen binding order or version"));
            }
            self.count += 1;
            slot
        };
        self.sites.push((site, slot));
        Ok(())
    }

    pub(super) fn complete(self, expected: usize) -> Res<Self> {
        if self.count != expected {
            return Err(stop("image slot count"));
        }
        Ok(self)
    }

    pub(super) fn bind(self, t: &mut Tx, length: usize) -> Vec<Option<u32>> {
        if self.sites.len() == self.count {
            return Vec::new();
        }
        let vars: Vec<_> = (0..self.count)
            .map(|slot| discard::bind_fetch(t, 3 + slot as u32 + u32::from(slot >= 4), false))
            .collect();
        let mut sites = vec![None; length];
        for (site, slot) in self.sites {
            sites[site] = Some(vars[slot]);
        }
        sites
    }
}