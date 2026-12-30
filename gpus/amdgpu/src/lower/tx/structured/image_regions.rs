use super::image_forms;
use super::{Flow, Graph, Plan, Res, Tx, stop};

#[derive(Default)]
pub(super) struct Control {
    pub(super) guarded: Vec<bool>,
    pub(super) masked: Vec<bool>,
}

impl Control {
    pub(super) fn prove(graph: &Graph, null: Option<usize>) -> Res<Self> {
        Self::regions(graph, null, false)
    }

    pub(super) fn cohorts(graph: &Graph) -> Res<Self> {
        Self::regions(graph, None, true)
    }

    fn regions(graph: &Graph, null: Option<usize>, cohorts: bool) -> Res<Self> {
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
                } else if name == "S_XOR_B64"
                    && i.field("SDST") == Some(126)
                    && matches!((i.field("SSRC0"), i.field("SSRC1")),
                        (Some(126), Some(r)) | (Some(r), Some(126)) if r == d)
                {
                    test = false;
                } else if !(name == "S_NOP"
                    || name.starts_with("V_")
                        && !name.starts_with("V_CMP")
                        && !name.starts_with("V_INTERP_")
                        && !name.contains("LANE")
                        && !name.contains("CNDMASK")
                        && !i.encoding().name.contains("DPP"))
                {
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
                    continue;
                }
                Flow::Jump(join) if name == "S_BRANCH" => {
                    if stack.pop() != Some(k + 1)
                        || join <= k + 1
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
            if name == "S_AND_SAVEEXEC_B64"
                && i.field("SSRC0") == Some(106)
                && matches!(i.field("SDST"), Some(0..=104))
                && nodes.get(k + 1).is_some_and(|n| n.inst.name() == "S_NOP")
            {
                mask = i.field("SDST");
                masked[k] = true;
                test = false;
                continue;
            }
            if matches!(name, "V_CMPX_LT_F32" | "V_CMPX_GT_F32")
                || name.starts_with("V_CMPX_")
                    && nodes.get(k + 1).is_some_and(|n| n.inst.name() == "S_NOP")
            {
                if k > 0
                    && nodes[k - 1].inst.name() != "S_MOV_B64"
                    && nodes
                        .iter()
                        .all(|n| matches!(n.flow, Flow::Next(_) | Flow::End))
                {
                    continue;
                }
                let Some(prev) = k.checked_sub(1).map(|j| &nodes[j].inst) else {
                    return Err(stop("image missing temporary EXEC"));
                };
                if prev.name() != "S_MOV_B64"
                    || prev.field("SSRC0") != Some(126)
                    || !matches!(prev.field("SDST"), Some(0..=104))
                    || i.encoding().name != "ENC_VOPC"
                    || guarded[k - 1] != guarded[k]
                {
                    return Err(stop("image unproved temporary EXEC"));
                }
                mask = prev.field("SDST");
                masked[k - 1..=k].fill(true);
                test = false;
                continue;
            }
            if let Some(data) = super::scalar::decode(i) {
                test |= data.sets_scc;
            } else if !(name.starts_with("V_")
                || matches!(name, "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH")
                || i.encoding().name == "ENC_SMEM")
            {
                test = false;
            }
        }
        if mask.is_some() || !stack.is_empty() {
            return Err(stop("image incomplete mask or region"));
        }
        for (k, node) in nodes.iter().enumerate() {
            let i = &node.inst;
            let data_move = i.name() == "S_MOV_B32"
                && matches!(i.field("SDST"), Some(0..=105))
                && matches!(
                    i.field("SSRC0"),
                    Some(0..=105 | 128..=208 | 240..=248 | 255)
                );
            let transition = cohorts
                && matches!(i.name(), "S_WQM_B64" | "S_MOV_B64" | "S_MOV_B32")
                && i.field("SDST") != Some(124);
            if guarded[k]
                && !masked[k]
                && !data_move
                && !transition
                && matches!(i.name(), "S_WQM_B64" | "S_MOV_B64" | "S_MOV_B32" | "EXP")
            {
                return Err(stop("image arm coverage or primitive change"));
            }
        }
        Ok(Self { guarded, masked })
    }
}

#[derive(Default)]
pub(super) struct Bindings {
    sites: Vec<(usize, usize)>,
    conditional: Vec<usize>,
    count: usize,
}

impl Bindings {
    pub(super) fn schedule(graph: &Graph, plan: &Plan) -> Res<Self> {
        super::loop_regions::ordered(plan, graph.nodes.len())?;
        Ok(Self::default())
    }

    pub(super) fn sample(
        &mut self,
        site: usize,
        source: [u32; 2],
        images: &[[u32; 2]],
        guarded: bool,
    ) -> Res<()> {
        let slot = if guarded
            && let Some(slot) = (0..self.count)
                .find(|slot| images[*slot] == source && !self.conditional.contains(slot))
        {
            slot
        } else {
            let slot = self.count;
            if images.get(slot) != Some(&source) {
                return Err(stop("image frozen binding order or version"));
            }
            if guarded {
                self.conditional.push(slot);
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

    pub(super) fn len(&self) -> usize {
        self.count
    }

    /// Frozen offsets are unique definitions: bind checked the ordered, disjoint
    /// loads and sample checked both reaching spans. Only equal view and sampler
    /// requirements may share a binding. Guarded uses already name an earlier slot.
    pub(super) fn compact(
        &mut self,
        graph: &Graph,
        images: &[[u32; 2]],
        selected: &mut Vec<usize>,
    ) -> Res<()> {
        let mut by_value = std::collections::BTreeMap::new();
        for (site, slot) in &mut self.sites {
            let inst = &graph.nodes[*site].inst;
            let key = (
                images[*slot],
                image_forms::view(inst)?,
                self.conditional.contains(slot).then_some(*slot),
            );
            *slot = *by_value.entry(key).or_insert_with(|| {
                let next = selected.len();
                selected.push(*slot);
                next
            });
        }
        self.count = selected.len();
        Ok(())
    }

    pub(super) fn bind(self, t: &mut Tx, graph: &Graph) -> Res<Vec<Option<u32>>> {
        if self.sites.len() == self.count {
            return Ok(Vec::new());
        }
        let mut vars = Vec::with_capacity(self.count);
        let mut sites = vec![None; graph.nodes.len()];
        for (site, slot) in self.sites {
            if slot == vars.len() {
                let form = image_forms::decode(&graph.nodes[site].inst)?;
                let float = t.m.t_f32();
                let (_, sampled) = form.types(t, float);
                vars.push(image_forms::bind(t, sampled));
            }
            sites[site] = Some(vars[slot]);
        }
        Ok(sites)
    }
}
