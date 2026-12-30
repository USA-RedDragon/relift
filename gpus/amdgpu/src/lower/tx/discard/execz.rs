use super::{EXEC_LO, Inst, Kind, Layout, Res, Tx, is_branch, unsupported};

fn preserves(i: &Inst, saved: u32) -> bool {
    match i.name() {
        "S_WAITCNT" | "S_NOP" | "S_INST_PREFETCH" => true,
        "S_MOV_B64" if i.field("SSRC0") == Some(EXEC_LO) => false,
        _ if i.encoding().name == "ENC_SMEM" => {
            Tx::pixel_snapshot_span(i).is_ok_and(|(d, n)| d + n <= saved || d >= saved + 2)
        }
        _ => {
            !is_branch(i.name())
                && !i.name().starts_with("V_CMPX_")
                && !i.name().contains("EXEC")
                && crate::cfg::scalar_writes(i, crate::cfg::WaveSize::Wave64)
                    & ((3 << saved) | (3 << EXEC_LO))
                    == 0
        }
    }
}

fn vector(i: &Inst) -> bool {
    i.encoding().name.contains("VOP")
        && !i.encoding().name.contains("DPP")
        && !i.name().starts_with("V_CMP_")
        && !i.name().contains("_CO_")
        && i.op()
            .operands
            .iter()
            .filter(|o| o.output)
            .all(|o| matches!(o.kind, Kind::Vgpr))
}

pub(super) fn prove(
    p: &[Inst],
    layout: &Layout<'_>,
    branch: usize,
    join: usize,
    previous_restore: usize,
) -> Res<()> {
    let restore = &p[join];
    let Some(saved) = restore
        .field("SSRC0")
        .filter(|r| *r <= super::super::VCC_LO && r.is_multiple_of(2))
    else {
        return unsupported(&p[branch], "pixel discard snapshot unproved wave branch");
    };
    if restore.name() != "S_MOV_B64"
        || restore.field("SDST") != Some(EXEC_LO)
        || !p[branch - 1].name().starts_with("V_CMPX_")
    {
        return unsupported(&p[branch], "pixel discard snapshot unproved wave branch");
    }
    let save = p[..branch - 1].iter().rposition(|i| !preserves(i, saved));
    if !save.is_some_and(|n| {
        p[n].name() == "S_MOV_B64"
            && (p[n].field("SSRC0") == Some(EXEC_LO) && p[n].field("SDST") == Some(saved)
                || previous_restore != 0
                    && n == previous_restore
                    && p[n].field("SDST") == Some(EXEC_LO)
                    && p[n].field("SSRC0") == Some(saved))
            && !(0..n).any(|k| layout.target(k).is_some_and(|j| n < j && j <= branch))
    }) {
        return unsupported(&p[branch], "pixel discard EXECZ saved mask");
    }
    for (k, op) in p.iter().enumerate().take(join).skip(branch + 1) {
        let masked = match op.name() {
            "S_CBRANCH_EXECZ" => layout.target(k) == Some(join),
            "S_NOP" | "S_WAITCNT" | "IMAGE_LOAD" | "IMAGE_SAMPLE_D" | "IMAGE_SAMPLE_L" => true,
            name => name.starts_with("V_CMPX_") || vector(op),
        };
        if !masked {
            return unsupported(op, "pixel discard EXECZ unmasked body");
        }
    }
    Ok(())
}
