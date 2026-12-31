use super::{Graph, Options, Res, SampledInputs, Tx, image_forms, op, stop};
use crate::lower::tx::STORAGE_INPUT;
use crate::{Decode, Isa};

/// Mesa d31140da ac_nir_lower_intrinsics_to_args.c:353-365. Only a
/// single-sample ID or a fine-rate field can be projected to zero. Retain
/// instruction size and stop at the first possible write on any path.
pub(super) fn project(graph: &mut Graph, addr: u32) -> Res<()> {
    let Some(reg) = SampledInputs::register(addr, 13) else {
        return Ok(());
    };
    if graph
        .nodes
        .iter()
        .enumerate()
        .any(|(site, n)| n.flow.successors().any(|to| to <= site))
    {
        return Ok(());
    }
    for node in &mut graph.nodes {
        let i = &mut node.inst;
        let [w, z, ..] = i.raw;
        if image_forms::sampled(i.name()) {
            let dst = z >> 8 & 255;
            if (dst..dst + image_forms::result_words(i)).contains(&reg) {
                break;
            }
            continue;
        }
        if !i.name().starts_with("V_") || i.name().starts_with("V_CMP") {
            continue;
        }
        let Some(dst) = i.field("VDST") else { break };
        if i.name() == "V_BFE_U32"
            && i.encoding().name == "ENC_VOP3"
            && w & 0xff00 == 0
            && z >> 27 == 0
            && z & 511 == 256 + reg
        {
            let offset = z >> 9 & 511;
            let width = z >> 18 & 511;
            if (129..=132).contains(&width)
                && [(130, 134), (136, 140)]
                    .iter()
                    .any(|&(lo, end)| offset >= lo && offset + width - 128 <= end)
            {
                *i = Isa::Ps5
                    .decode(&[0x7e00_02ff | dst << 17, 0])
                    .map_err(|_| stop("ancillary projection"))?;
            }
        }
        if dst == reg {
            break;
        }
    }
    Ok(())
}

/// Mesa d31140da ac_nir_lower_ps_early.c:536-537. The runtime checks
/// single-sample fine rasterization and rejects custom sample locations.
/// Read each SPIR-V builtin once, then fan out to the packed input pairs.
pub(super) fn emit(t: &mut Tx, options: &Options, unlinked: bool) -> Res<()> {
    let addr = options.ps_input_addr;
    let mut launch = options.clone();
    let direct = !unlinked && addr & 0x77 == 2;
    launch.ps_live_inputs = Some(addr & 0x700 | if direct { 2 } else { 0 });
    t.graphics_inputs(&launch)?;
    if !direct && !unlinked {
        let center = if addr & 7 != 0 { 2 } else { 0 };
        let linear = if addr & 0x70 != 0 { 32 } else { 0 };
        let mask = center | linear;
        t.pixel_inputs(mask, None)?;
        let zero = t.cu(0);
        for (group, bit) in [(4..7, 5), (0..3, 1)] {
            let Some(src) = SampledInputs::register(mask, bit) else {
                continue;
            };
            let i = t.vreg(src, zero);
            let j = t.vreg(src + 1, zero);
            for b in group {
                if let Some(dst) = SampledInputs::register(addr, b) {
                    t.set_vreg(dst, zero, i);
                    t.set_vreg(dst + 1, zero, j);
                }
            }
        }
    }
    if let Some(dst) = SampledInputs::register(addr, 14) {
        let zero = t.cu(0);
        let mask = t.m.t_array(t.u32t, 1);
        let var = t.io_var(STORAGE_INPUT, mask, None, Some(20));
        let ptr = t.m.t_ptr(STORAGE_INPUT, t.u32t);
        let elem = t.m.emit(op::ACCESS_CHAIN, ptr, &[var, zero]);
        let bits = t.m.emit(op::LOAD, t.u32t, &[elem]);
        let value = if let Some(real) = t.checked_real {
            t.sel(real, bits, zero)
        } else {
            let helper = t.helper_invocation();
            let inactive = t.m.emit(op::LOAD, t.boolt, &[helper]);
            t.sel(inactive, zero, bits)
        };
        t.set_vreg(dst, zero, value);
    }
    Ok(())
}
