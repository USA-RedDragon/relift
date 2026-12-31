use super::{Graph, Options, Register, Res, SampledInputs, launch, reads, stop};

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

/// Keep the noncombined packed emitter's PARAM0..7 bound. Do not enable
/// the sampled texture ABI to gain extra attributes or a P1LV addend.
pub(super) fn linkage(graph: &Graph, options: &Options, inputs: &SampledInputs) -> Res<()> {
    if inputs.packed != 0 && options.dx10_clamp != Some(true) {
        return Err(stop("PIX1 packed clamp"));
    }
    if inputs.packed >> 16 != 0 {
        return Err(stop("PIX1 packed parameter range"));
    }
    for node in &graph.nodes {
        match node.inst.name() {
            "V_INTERP_MOV_F32" if node.inst.field("VSRC") != Some(2) => {
                return Err(stop("PIX1 requires flat P0"));
            }
            "V_INTERP_P1LV_F16" => return Err(stop("PIX1 packed P1LV")),
            _ => (),
        }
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
