use super::{Inst, Layout};

pub(super) fn boundary(p: &[Inst], layout: &Layout<'_>) -> Option<usize> {
    let end = p.windows(2).position(|pair| {
        pair[0].name() == "EXP"
            && pair[0].field("EN").is_some_and(|en| en != 0)
            && pair[1].name() == "S_ENDPGM"
    })? + 1;
    (0..end)
        .any(|k| layout.target(k).is_some_and(|target| target >= end))
        .then_some(end)
}

/// Inspect the block from its actual entry: jumping past EXEC=0 cannot
/// authorize a disabled MRT export that relies on that clear.
pub(super) fn quiet(p: &[Inst], target: usize, mov: &str, execz: bool) -> bool {
    let mut clear = false;
    let mut null = false;
    for i in &p[target..] {
        match i.name() {
            "S_ENDPGM" => return null || execz || clear,
            "S_NOP" | "S_WAITCNT" => (),
            n if !null
                && n == mov
                && i.field("SDST") == Some(126)
                && i.field("SSRC0") == Some(128) =>
            {
                clear = true;
            }
            "EXP"
                if !null
                    && i.field("EN") == Some(0)
                    && i.field("DONE") == Some(1)
                    && i.field("VM") == Some(1)
                    && (i.field("TGT") == Some(9)
                        || clear && matches!(i.field("TGT"), Some(0 | 8))) =>
            {
                null = true;
            }
            _ => return false,
        }
    }
    false
}

pub(super) fn access(i: &Inst) -> bool {
    i.encoding().name == "ENC_SMEM"
        || [
            "IMAGE_", "BUFFER_", "TBUFFER_", "FLAT_", "GLOBAL_", "DS_", "SCRATCH_",
        ]
        .iter()
        .any(|prefix| i.name().starts_with(*prefix))
}

/// Vector arithmetic leaves SCC and EXEC alone; the independent coverage
/// proof rejects any write overlapping either word of the saved mask.
pub(super) fn independent(i: &Inst) -> bool {
    matches!(i.name(), "S_NOP" | "S_WAITCNT" | "S_INST_PREFETCH")
        || matches!(i.encoding().name, "ENC_VOP1" | "ENC_VOP2")
            && !i.name().contains("LANE")
            && !i.name().starts_with("V_CMPX_")
}
