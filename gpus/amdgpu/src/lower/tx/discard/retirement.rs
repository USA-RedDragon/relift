use super::{EXEC_LO, Inst, Layout, Options, Res, Tx, is_branch, op, stop};
use crate::cfg::{Graph, WaveSize, progress};

#[derive(Clone, Copy)]
pub(super) struct Retirement {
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
        let Some(latch) = body.iter().position(|i| i.name() == "S_BRANCH") else {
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
        let words: Vec<_> = p
            .iter()
            .flat_map(|i| &i.raw[..i.words()])
            .copied()
            .collect();
        let bound = Graph::decode(crate::Isa::Ps5, &words)
            .ok()
            .filter(|g| g.nodes.len() == p.len())
            .and_then(|g| progress::prove(&g, wave).ok());
        if !matches!(
            bound.as_ref().and_then(|b| b.get(&head)),
            Some(progress::Bound::Constant(1..=256))
        ) {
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

    pub fn emit(self, t: &mut Tx, body: &[Inst], shadow: &mut Option<(u32, u32)>) -> Res<()> {
        let [header, test, run, cont, merge] = [(); 5].map(|_| t.m.id());
        t.m.emit_void(op::BRANCH, &[header]);
        t.m.emit_void(op::LABEL, &[header]);
        t.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        t.m.emit_void(op::BRANCH, &[test]);
        t.m.emit_void(op::LABEL, &[test]);
        for i in &body[self.head..self.exit] {
            if i.encoding().name == "ENC_SMEM"
                && let Some((binding, offset)) = shadow.as_mut()
            {
                t.pixel_snapshot_load(i, *binding, offset)?;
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
        t.m.emit_void(op::BRANCH, &[cont]);
        t.m.emit_void(op::LABEL, &[cont]);
        t.m.emit_void(op::BRANCH, &[header]);
        t.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }
}

pub(super) fn snapshot_addresses(p: &[Inst], layout: &Layout<'_>, wide: bool) -> Res<()> {
    let mut edges = (0..p.len()).filter_map(|k| {
        let head = layout.target(k)?;
        (head <= k).then_some((head, k))
    });
    let Some((head, latch)) = edges.next() else {
        return Ok(());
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
    for i in body {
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
            return stop("discard loop scalar index not invariant");
        }
        if conditional {
            return stop("discard loop conditional scalar read");
        }
    }
    Ok(())
}
