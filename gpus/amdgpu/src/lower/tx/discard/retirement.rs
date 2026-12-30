use super::{EXEC_LO, Inst, Layout, Options, Res, Tx, is_branch, op, stop};
use crate::cfg::{Graph, WaveSize, progress};

#[derive(Clone, Copy)]
pub(in crate::lower::tx) struct Retirement {
    pub head: usize,
    pub exit: usize,
    pub latch: usize,
    pub saved: u32,
}

impl Retirement {
    pub fn prove(
        p: &[Inst],
        body: &[Inst],
        layout: &Layout<'_>,
        options: &Options,
        snapshot: bool,
    ) -> Res<Option<Self>> {
        let Some(latch) = (0..body.len()).find(|&k| {
            body[k].name() == "S_BRANCH"
                && !(snapshot && layout.target(k).is_some_and(|end| end > k))
        }) else {
            return Ok(None);
        };
        let Some(head) = layout.target(latch).filter(|&h| h > 0 && h < latch) else {
            return stop("unstructured discard branch");
        };
        let wave = if options.wave64 {
            WaveSize::Wave64
        } else {
            WaveSize::Wave32
        };
        let bound = loop_bound(p, head, wave);
        if !matches!(bound, Some(progress::Bound::Constant(1..=256))) {
            return stop("discard loop work bound");
        }
        let save = &p[head - 1];
        let saved = save.field("SDST").unwrap_or(127);
        let (mov, andn) = if options.wave64 {
            ("S_MOV_B64", "S_ANDN2_B64")
        } else {
            ("S_MOV_B32", "S_ANDN2_B32")
        };
        let Some((restore, suffix)) = body[latch + 1..].split_first() else {
            return stop("discard loop missing restore");
        };
        if save.name() != mov
            || save.field("SSRC0") != Some(EXEC_LO)
            || saved >= 106
            || restore.name() != mov
            || restore.field("SDST") != Some(EXEC_LO)
            || restore.field("SSRC0") != Some(saved)
            || !matches!(suffix, [test] if test.name() == "S_CBRANCH_EXECZ")
            || body[..head].iter().enumerate().any(|(k, i)| {
                is_branch(i.name())
                    && !(snapshot
                        && matches!(i.name(), "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
                        && layout.target(k).is_some_and(|end| k < end && end < head))
            })
        {
            return stop("discard loop saved coverage lifetime");
        }
        let Some(exit) = (head..latch).find(|&k| {
            p[k].name() == "S_CBRANCH_EXECZ"
                || p[k].name() == "S_CBRANCH_SCC0" && p[k - 1].name() == "S_CMP_LT_U32"
        }) else {
            return stop("discard loop missing EXEC or scalar exit");
        };
        if layout.target(exit) != Some(latch + 1)
            || !matches!(p[latch - 1].name(), "S_ADD_I32" | "S_ADD_U32")
            || exit >= latch - 1
        {
            return stop("discard loop exit or step");
        }
        for k in head..latch - 1 {
            let i = &p[k];
            let ok = match i.name() {
                _ if snapshot && k < exit && i.encoding().name == "ENC_SMEM" => true,
                "S_WAITCNT" if snapshot && k < exit => i.raw[0] & 0x3f00 == 0,
                "V_CMPX_LT_U32" | "V_CMPX_LT_F32" => k < exit,
                "S_CMP_LT_U32" => k < exit && i.encoding().name == "ENC_SOPC",
                "S_ADDK_I32" | "S_MULK_I32" => {
                    k > exit
                        && i.field("SDST").is_some_and(|d| {
                            d < 106 && d != saved && (!options.wave64 || d != saved + 1)
                        })
                }
                "V_AND_B32" => k < exit && i.encoding().name == "ENC_VOP2",
                "V_CMPX_NE_U32" => k < exit && i.encoding().name == "ENC_VOPC",
                "S_CBRANCH_EXECZ" | "S_CBRANCH_SCC0" => k == exit,
                "V_CMP_LT_F32" => i.encoding().name == "ENC_VOPC" && k > exit,
                name if name == andn => {
                    k > exit
                        && i.field("SDST") == Some(saved)
                        && i.field("SSRC0") == Some(saved)
                        && i.field("SSRC1") == Some(106)
                        && p[k - 1].name() == "V_CMP_LT_F32"
                }
                "V_MOV_B32" => i.encoding().name == "ENC_VOP1",
                "V_ADD_F32" | "V_MUL_F32" => i.encoding().name == "ENC_VOP2",
                _ => false,
            };
            if !ok {
                return super::unsupported(i, "discard loop body");
            }
        }
        Ok(Some(Self {
            head,
            exit,
            latch,
            saved,
        }))
    }

    pub fn emit(
        self,
        t: &mut Tx,
        body: &[Inst],
        shadow: &mut Option<(u32, u32)>,
        array: Option<(usize, u32)>,
    ) -> Res<()> {
        let [header, test, run, cont, merge] = [(); 5].map(|_| t.m.id());
        t.m.emit_void(op::BRANCH, &[header]);
        t.m.emit_void(op::LABEL, &[header]);
        t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        t.m.emit_void(op::BRANCH, &[test]);
        t.m.emit_void(op::LABEL, &[test]);
        for (k, i) in body.iter().enumerate().take(self.exit).skip(self.head) {
            if i.encoding().name == "ENC_SMEM"
                && let Some((binding, offset)) = shadow.as_mut()
            {
                if let Some((_, count)) = array.filter(|&(site, _)| site == k) {
                    let (dst, _) = Tx::pixel_snapshot_span(i)?;
                    let bytes = t.sreg(i.raw[1] >> 25);
                    let turn = t.opk(op::SHIFT_RIGHT_LOGICAL, bytes, 2);
                    let index = t.opk(op::I_ADD, turn, *offset);
                    let zero = t.cu(0);
                    let ptr =
                        t.m.emit(op::ACCESS_CHAIN, t.pword, &[*binding, zero, index]);
                    let val = t.m.emit(op::LOAD, t.u32t, &[ptr]);
                    t.set_sreg(dst, val);
                    *offset += count;
                } else {
                    t.pixel_snapshot_load(i, *binding, offset)?;
                }
            } else {
                t.inst(i)?;
            }
        }
        let done = t.branch_cond(&body[self.exit])?;
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[done, merge, run]);
        t.m.emit_void(op::LABEL, &[run]);
        for i in &body[self.exit + 1..self.latch] {
            t.inst(i)?;
        }
        if body[self.latch].name() == "S_BRANCH" {
            t.m.emit_void(op::BRANCH, &[cont]);
        } else {
            let again = t.branch_cond(&body[self.latch])?;
            t.m.emit_void(op::BRANCH_CONDITIONAL, &[again, cont, merge]);
        }
        t.m.emit_void(op::LABEL, &[cont]);
        t.m.emit_void(op::BRANCH, &[header]);
        t.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }
}

fn loop_bound(p: &[Inst], head: usize, wave: WaveSize) -> Option<progress::Bound> {
    let words: Vec<_> = p
        .iter()
        .flat_map(|i| &i.raw[..i.words()])
        .copied()
        .collect();
    let graph = Graph::decode(crate::Isa::Ps5, &words).ok()?;
    (graph.nodes.len() == p.len()).then_some(())?;
    progress::prove(&graph, wave).ok()?.get(&head).copied()
}

pub(in crate::lower::tx) fn snapshot_addresses(
    p: &[Inst],
    layout: &Layout<'_>,
    wide: bool,
) -> Res<Option<(usize, u32)>> {
    let mut edges = (0..p.len()).filter_map(|k| {
        let head = layout.target(k)?;
        (head <= k).then_some((head, k))
    });
    let Some((head, latch)) = edges.next() else {
        return Ok(None);
    };
    if edges.next().is_some() {
        return stop("snapshot needs one loop");
    }
    let body = &p[head..=latch];
    let wave = if wide {
        WaveSize::Wave64
    } else {
        WaveSize::Wave32
    };
    let writes = body
        .iter()
        .fold(0u128, |set, i| set | crate::cfg::scalar_writes(i, wave));
    let mut conditional = false;
    let mut array = None;
    for (k, i) in body.iter().enumerate() {
        conditional |= is_branch(i.name());
        if i.encoding().name != "ENC_SMEM" {
            continue;
        }
        let base = (i.raw[0] & 63) * 2;
        let span = if i.name().starts_with("S_BUFFER_") {
            4
        } else {
            2
        };
        if base + span > 106 || writes & (((1u128 << span) - 1) << base) != 0 {
            return stop("discard loop scalar root not invariant");
        }
        let index = i.raw[1] >> 25;
        if index != 125 && writes & (1 << index) != 0 {
            let step = &p[latch.saturating_sub(1)];
            if index >= 106
                || i.name() != "S_BUFFER_LOAD_DWORD"
                || head < 2
                || latch <= head + 1
                || p[head - 2].name() != "S_MOV_B32"
                || p[head - 2].field("SDST") != Some(index)
                || p[head - 2].field("SSRC0") != Some(128)
                || p[..head].iter().any(|op| is_branch(op.name()))
                || !matches!(step.name(), "S_ADD_U32" | "S_ADD_I32")
                || step.field("SDST") != Some(index)
                || step.field("SSRC0") != Some(index)
                || step.field("SSRC1") != Some(132)
                || p[head - 1..latch - 1]
                    .iter()
                    .any(|op| crate::cfg::scalar_writes(op, wave) & (1 << index) != 0)
                || body
                    .iter()
                    .filter(|op| op.encoding().name == "ENC_SMEM")
                    .count()
                    != 1
            {
                return stop("discard loop scalar index not invariant");
            }
            let Some(progress::Bound::Constant(count @ 1..=128)) = loop_bound(p, head, wave) else {
                return stop("discard loop scalar array bound");
            };
            array = Some((head + k, count as u32));
        }
        if conditional {
            return stop("discard loop conditional scalar read");
        }
    }
    Ok(array)
}
