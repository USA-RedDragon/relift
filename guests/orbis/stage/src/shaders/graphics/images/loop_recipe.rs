use relift_gpu_amdgpu::cfg::Layout;
use relift_gpu_amdgpu::{Decode, Inst, Isa};

/// A recipe-only view. Lowering uses the original code and must independently
/// prove control, unconditional image visits, invariant bindings and progress.
/// Repeated reads must be revalidated against the original loop by the GPU proof.
pub(super) fn project(program: &[Inst]) -> Result<Option<Vec<Inst>>, &'static str> {
    let layout = Layout::new(program).ok_or("image loop layout")?;
    let mut start = program.len();
    let mut cyclic = false;
    for site in 0..program.len() {
        if let Some(to) = layout.target(site) {
            start = start.min(site).min(to);
            cyclic |= to <= site;
        }
    }
    if !cyclic {
        return Ok(None);
    }
    let nop = Isa::Ps5
        .decode(&[0xbf80_0000])
        .map_err(|_| "image loop recipe decode")?;
    let mut recipes = program.to_vec();
    let mut control = false;
    for i in &mut recipes[start..] {
        if i.encoding().name == "ENC_SMEM" && control {
            return Err("image loop scalar read after control");
        }
        if i.name().contains("BRANCH") || i.name().starts_with("S_CMP_") {
            control = true;
            *i = nop;
        }
    }
    Ok(Some(recipes))
}
