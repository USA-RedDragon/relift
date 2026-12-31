use super::{Graph, Register, Res, SampledInputs, launch, reads, stop};

/// The live facts track the lifetime of one I/J pair, in v0:v1. The
/// ordinary sampled launcher preserves the packed offsets of all suffixes.
pub(super) fn validate(addr: u32) -> Res<()> {
    if !SampledInputs::valid(addr) {
        return Err(stop("PIX1 unsupported input layout"));
    }
    if addr & 0x77 != 2 {
        return Err(stop("PIX1 requires one perspective center pair"));
    }
    Ok(())
}

/// The shared projection stops at vector ALU and image clobbers and rejects
/// backedges. PIX1 additionally admits buffer and global reads. Keep the
/// original extract if any such load can replace the ancillary word.
pub(super) fn project(graph: &mut Graph, addr: u32) -> Res<()> {
    let Some(reg) = SampledInputs::register(addr, 13) else {
        return Ok(());
    };
    for node in &graph.nodes {
        if reads::handles(&node.inst)
            && reads::access(&node.inst)?
                .write
                .contains(&Register::Vector(reg))
        {
            return Ok(());
        }
    }
    launch::project(graph, addr)
}
