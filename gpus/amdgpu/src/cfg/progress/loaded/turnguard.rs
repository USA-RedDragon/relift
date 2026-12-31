//! Only a guarded conditional worker may use these regions. Never feed a
//! partial scalar plan to the unguarded snapshot work calculation.
use super::{
    BTreeMap, Flow, Graph, Inst, Loop, Plan, Region, Snapshot, WaveSize, effects, regions, snapshot,
};
use crate::table::Kind;

#[derive(Clone, Copy, Debug)]
pub(crate) struct Split {
    pub exit: usize,
    pub latch: usize,
    pub limit: u32,
}

fn writes_limit(i: Inst, limit: u32) -> bool {
    if i.name().contains("MOVREL") {
        return true;
    }
    i.op()
        .operands
        .iter()
        .filter(|o| o.output && matches!(o.kind, Kind::Vgpr | Kind::VgprOrLds))
        .any(|o| {
            let Some(d) = o.field.and_then(|f| i.field(f)) else {
                return true;
            };
            let width = if i.name().starts_with("IMAGE_") {
                5
            } else {
                u32::from(o.bits).div_ceil(32).max(1)
            };
            d <= limit && limit < d + width
        })
}

impl Region<'_> {
    fn split(&self) -> Result<Split, &'static str> {
        let h = self.header;
        let latch = (h..self.nodes.len())
            .rfind(|&k| self.inside(k))
            .ok_or("empty")?;
        if self.nodes[latch].flow != Flow::Jump(h) || self.nodes[latch].inst.name() != "S_BRANCH" {
            return Err("latch");
        }
        let mut gate = None;
        let mut exit = None;
        for k in h..latch {
            let n = &self.nodes[k];
            if !self.inside(k) {
                return Err("span");
            }
            if exit.is_none() {
                match n.flow {
                    Flow::Next(to) if to == k + 1 => match n.inst.name() {
                        "S_NOP" | "S_WAITCNT" => (),
                        "V_CMPX_LT_I32"
                            if n.inst.encoding().name == "ENC_VOPC" && gate.is_none() =>
                        {
                            gate = Some(n.inst)
                        }
                        _ => return Err("pretest"),
                    },
                    Flow::Branch { taken, fallthrough }
                        if taken > latch
                            && fallthrough == k + 1
                            && n.inst.name() == "S_CBRANCH_EXECZ"
                            && gate.is_some() =>
                    {
                        exit = Some(k)
                    }
                    _ => return Err("exit"),
                }
            } else if n.flow.successors().next().is_none()
                || n.flow.successors().any(|to| to <= k || to > latch)
            {
                return Err("bodyEdge");
            }
        }
        let exit = exit.ok_or("exit")?;
        let cmp = gate.ok_or("compare")?;
        let c = cmp.field("SRC0").filter(|&c| c < 106).ok_or("counter")?;
        let limit = cmp.field("VSRC1").ok_or("limit")?;
        if self.counter(c as usize, 1)?.start != 0 {
            return Err("reset");
        }
        let mut add = None;
        let mut copy = None;
        for k in exit + 1..latch {
            let i = self.nodes[k].inst;
            let writes = self.effects[k].0;
            if writes == u128::MAX {
                return Err("unknownEffect");
            }
            if writes & (3 << 126) != 0 && !i.name().starts_with("V_CMPX_") {
                return Err("execRestore");
            }
            if writes_limit(i, limit) {
                return Err("limitWrite");
            }
            if writes & (1 << c) != 0 {
                let (_, t) = add.ok_or("earlyCounterWrite")?;
                if copy.is_some()
                    || i.name() != "S_MOV_B32"
                    || i.field("SDST") != Some(c)
                    || i.field("SSRC0") != Some(t)
                {
                    return Err("copy");
                }
                copy = Some(k);
            }
            if let Some((_, t)) = add
                && copy.is_none()
                && writes & (1 << t) != 0
            {
                return Err("tempWrite");
            }
            if i.name() == "S_ADD_I32"
                && matches!((i.field("SSRC0"), i.field("SSRC1")), (Some(a), Some(129)) | (Some(129), Some(a)) if a == c)
            {
                let t = i
                    .field("SDST")
                    .filter(|&d| d < 106 && d != c)
                    .ok_or("temp")?;
                if add.replace((k, t)).is_some() {
                    return Err("secondAdd");
                }
            }
        }
        let (step, _) = add.ok_or("step")?;
        let copy = copy.ok_or("copy")?;
        for required in [step, copy] {
            if (exit + 1..required).any(|k| self.nodes[k].flow.successors().any(|to| to > required))
            {
                return Err("bypass");
            }
        }
        Ok(Split { exit, latch, limit })
    }
}

pub(crate) struct Mixed {
    pub loaded: BTreeMap<usize, Loop>,
    pub sources: Vec<Snapshot>,
    pub split: BTreeMap<usize, Split>,
}

pub(crate) fn analyze(graph: &Graph, roots: &[u8]) -> Result<Mixed, &'static str> {
    let mut seen = vec![false; graph.nodes.len()];
    let mut split = BTreeMap::new();
    let mut loops = BTreeMap::new();
    regions(graph, WaveSize::Wave64, effects, |r| {
        for (n, used) in seen.iter_mut().enumerate() {
            if r.inside(n) && std::mem::replace(used, true) {
                return Err("FAST overlapping loops");
            }
        }
        if r.partition()?.is_some() {
            return Err("FAST partition loop");
        }
        if let Ok(region) = r.loaded_loop() {
            loops.insert(r.header, region);
        } else {
            split.insert(r.header, r.split()?);
        }
        Ok(())
    })?;
    if split.is_empty() {
        return Err("FAST missing signed pretest");
    }
    let plan = Plan {
        nodes: graph.nodes.len() as u64,
        loops,
        partitions: BTreeMap::new(),
    };
    let (plan, sources) = snapshot::sources(graph, roots, plan)?;
    Ok(Mixed {
        loaded: plan.loops,
        sources,
        split,
    })
}
