use super::super::{MaskWidth, dpp};
use super::{CheckedSite, Graph, Options, Recipe, Res, Route, lower, prove, stop};
use crate::Inst;

const OPERATIONS: [&str; 3] = ["V_MOV_B32", "V_ADD_F32", "V_SUB_F32"];

pub(super) fn validate(i: &Inst, options: &Options) -> Res<()> {
    dpp::effect(i, MaskWidth::from_wide(options.wave64))?;
    if !OPERATIONS.contains(&i.name()) {
        return Err(stop(&format!("checked DPP opcode {}", i.name())));
    }
    Ok(())
}

/// Use the same helper and scalar participation proof even without images.
/// The site, root and immutable view are common to the quad. All four lanes
/// hit or terminate; the real/helper split only occurs on a terminating miss.
pub(in super::super) fn unsampled(
    graph: &Graph,
    words: &[u32],
    options: &Options,
    cutoff: Option<u32>,
) -> Res<(Vec<u32>, Vec<CheckedSite>)> {
    if cutoff.is_some() {
        return Err(stop("checked DPP cutoff"));
    }
    if options.combined_sampler || !matches!(options.ps_input_addr, 2 | 0x302) {
        return Err(stop("checked DPP unsampled launch"));
    }
    let proof = prove(graph, options, &[], false, false, None)?;
    let recipe = Recipe {
        retired_tail: false,
        proof,
        loads: &[],
        samples: &[],
        descriptors: &[],
    };
    let mut launch = options.clone();
    launch.combined_sampler = true;
    if launch.ps_input_addr == 0x302 && launch.ps_live_inputs.is_none() {
        launch.ps_live_inputs = Some(0x300);
    }
    let module = lower(words, &launch, Route::CheckedImages(&recipe))?;
    Ok((module, recipe.proof.sites))
}

#[test]
fn checked_descriptor_dpp_is_vector_only() {
    assert_eq!(OPERATIONS, ["V_MOV_B32", "V_ADD_F32", "V_SUB_F32"]);
}
