use super::{Flow, Graph, Res, Tx, stop};

/// One entry per read, in draw recipe order. Site is the instruction index;
/// offset is the first word of the load in the frozen binding.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FrozenLoad {
    pub site: usize,
    pub dst: u32,
    pub words: u32,
    pub offset: u32,
    pub guarded: bool,
}

pub(super) fn bind(
    graph: &Graph,
    loads: &[FrozenLoad],
    guards: Option<&[bool]>,
) -> Res<Vec<Option<u32>>> {
    let mut slots = vec![None; graph.nodes.len()];
    let mut ordinal = 0;
    let mut offset = 0;
    let mut guard_end = 0;
    for (site, node) in graph.nodes.iter().enumerate() {
        match node.flow {
            _ if guards.is_some() => (),
            Flow::Next(_) => (),
            Flow::End if site + 1 == graph.nodes.len() => (),
            Flow::Branch { taken, .. }
                if site >= guard_end
                    && taken > site
                    && matches!(node.inst.name(), "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") =>
            {
                guard_end = taken;
            }
            _ => return Err(stop("frozen scalar control")),
        }
        if node.inst.encoding().name != "ENC_SMEM" {
            continue;
        }
        let (dst, words) = Tx::pixel_snapshot_span(&node.inst)?;
        let expected = FrozenLoad {
            site,
            dst,
            words,
            offset,
            guarded: guards.map_or(site < guard_end, |g| g[site]),
        };
        if offset + words > crate::lower::MAX_STRUCTURED_WORDS {
            return Err(stop("structured snapshot word limit"));
        }
        if loads.get(ordinal) != Some(&expected)
            || dst + words > if guards.is_some() { 108 } else { 106 }
        {
            return Err(stop("frozen scalar site or span"));
        }
        slots[site] = Some(offset);
        ordinal += 1;
        offset += words;
    }
    if ordinal != loads.len() || (ordinal == 0 && guards.is_none()) {
        return Err(stop("frozen scalar recipe count"));
    }
    Ok(slots)
}
