use super::{Inst, LowerError, Options, Res, Variant, ngg_compute, translate};
use crate::{Isa, cfg::Graph, lower::ngg_lds_broadcast};

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(format!("NGG FAST {reason}"))
}

/// Lower an explicit FAST group to one compute invocation per Wave64.
/// This opt-in contract is not inferred from the amplification ceiling:
/// one or two waves with consecutive merged indices from zero, a shared
/// 512-byte LDS block and each wave's lane-zero v5 supplied at binding
/// zero, word `wave_index` (no guest user SGPRs).
/// The caller must dispatch once and consume the NGG indexed reader layout.
/// Only three vertices and one triangle are published, within both 128 limits.
pub fn lower_ps5_fast_wave64(words: &[u32], waves: u32) -> Res<Vec<u32>> {
    if !matches!(waves, 1 | 2) {
        return Err(stop("wave count"));
    }
    let graph = Graph::decode(Isa::Ps5, words).map_err(|_| stop("graph"))?;
    let mut next = 0;
    let mut program = Vec::with_capacity(graph.nodes.len());
    for node in &graph.nodes {
        if node.word != next {
            return Err(stop("sparse program"));
        }
        next += node.inst.words();
        program.push(node.inst);
    }
    if next != words.len() {
        return Err(stop("trailing program"));
    }
    crate::lower::validate_target(Isa::Ps5, &program, super::Stage::Geometry)?;
    let proof = ngg_lds_broadcast(&graph).ok_or_else(|| stop("broadcast"))?;
    let (prefix, rest) = program.split_at(proof.reader + 1);
    let [full, wave, _, _, _, _, _, wait, barrier, _, _] = prefix else {
        return Err(stop("broadcast schedule"));
    };
    if proof.writer != 5
        || full.raw[0] != 0xbefe04c1
        || wave.name() != "S_BFE_U32"
        || wait.raw[0] != 0xbf8c0000
        || barrier.raw[0] != 0xbf8a0000
    {
        return Err(stop("broadcast guard"));
    }
    let [drain, remaining @ ..] = rest else {
        return Err(stop("missing drain"));
    };
    if drain.raw[0] != 0xbf8c0000 || proof.destination == 5 || prefix[10].raw[1] as u8 == 5 {
        return Err(stop("drain or v5 clobber"));
    }
    let mut body = remaining;

    if waves == 2 {
        let [exit, active @ ..] = body else {
            return Err(stop("missing wave exit"));
        };
        if exit.name() != "S_CBRANCH_SCC0"
            || (exit.raw[0] as i16) < 0
            || usize::from(exit.raw[0] as u16) + 1 != active.iter().map(Inst::words).sum::<usize>()
        {
            return Err(stop("wave zero must exit at endpgm"));
        }
        body = active;
    }
    let (tail, inputs) = consumers(body, proof.destination)?;
    if tail.iter().any(|i| {
        i.name() == "S_BARRIER"
            || i.name() == "S_MOV_B64" && !matches!(i.raw[0], 0xbefe0481 | 0xbefe0487)
    }) {
        return Err(stop("export mask"));
    }
    ngg_compute::validate(tail, 3, &inputs)?;
    let mut options = Options::compute_wave(0, [64 * waves, 1, 1], 0, 0);
    options.wave64 = true;
    options.workgroup.as_mut().unwrap().lds_blocks = 1;
    translate(&program, &options, Variant::NggCompute(3))
}

/// S_BFE_U32 sets SCC iff the wave index is nonzero. The intervening
/// moves, DS accesses and synchronization preserve it. With two waves
/// the SCC0 exit thus leaves wave one as sole publisher.
/// With full EXEC, mbcnt_lo(-1, base) is base + min(lane, 32),
/// so the strict comparison selects exactly lanes 0, 1 and 2.
fn consumers(rest: &[Inst], payload: u8) -> Res<(&[Inst], [u8; 2])> {
    let [select, first, restore, rank, compare, copy, tail @ ..] = rest else {
        return Err(stop("consumers"));
    };
    let scalar = first.raw[0] >> 17 & 255;
    let local = select.raw[0] == 0xbefe0481 && first.raw[0] & 511 == 261;
    if !(0xbefe0481..=0xbefe04c0).contains(&select.raw[0])
        || first.name() != "V_READFIRSTLANE_B32"
        || first.encoding().name != "ENC_VOP1"
        || !local && first.raw[0] & 511 != 256 + u32::from(payload)
        || scalar >= 106
        || restore.raw[0] != 0xbefe04c1
    {
        return Err(stop("first lane"));
    }
    let lane = rank.raw[0] as u8;
    let base = rank.raw[1] >> 9;
    if rank.raw[0] & !255 != 0xd7650000
        || rank.raw[1] & 511 != 193
        || !(128..=189).contains(&base)
        || compare.name() != "V_CMPX_GT_U32"
        || compare.encoding().name != "ENC_VOPC"
        || compare.raw[0] & 511 != base + 3
        || compare.raw[0] >> 9 & 255 != u32::from(lane)
    {
        return Err(stop("dense compare"));
    }
    let color = (copy.raw[0] >> 17) as u8;
    if copy.name() != "V_MOV_B32"
        || copy.encoding().name != "ENC_VOP1"
        || copy.raw[0] & 511 != scalar
        || color == lane
    {
        return Err(stop("scalar copy"));
    }
    Ok((tail, [lane, color]))
}
