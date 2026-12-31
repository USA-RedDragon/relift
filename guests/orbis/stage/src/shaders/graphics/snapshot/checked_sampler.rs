use super::{Source, State, scalar};
use relift_gpu_amdgpu::lower::{CheckedSite, Options, SamplerRecipe, SamplerValue};
use relift_gpu_amdgpu::{Decode, Isa};
use std::fmt::Write;

#[cfg(all(test, target_os = "linux"))]
mod tests;

/// Build-only output. Bind the callback and the site table to this exact
/// projected code, launch and use node, never to the unprojected input.
pub struct CheckedSampler {
    pub code: Vec<u32>,
    pub node: usize,
    /// Empty if no payload word reaches this sampler.
    pub sites: Vec<CheckedSite>,
    pub callback: String,
}

/// Emit an isolated four-word callback for one checked image use. The caller
/// assigns a unique row and supplies a checked immutable read_word callback:
/// 33 + 16 * byte_site + word, only for a complete hit in this attempt.
/// Missing, stale or unauthorized inputs must return false. This is not a
/// catalog entry or permission to access texture backing.
pub fn emit_checked_sampler(
    words: &[u32],
    options: &Options,
    node: usize,
    row: usize,
) -> Result<CheckedSampler, String> {
    let code = CheckedSampler::project(words, options)?;
    let recipe = SamplerRecipe::prove(&code, options, node).map_err(|e| e.to_string())?;
    emit_recipe(code, options, node, row, recipe)
}

impl CheckedSampler {
    pub(in super::super) fn project(words: &[u32], options: &Options) -> Result<Vec<u32>, String> {
        let program = Isa::Ps5
            .decode_all(words)
            .map_err(|_| "checked sampler decode")?;
        let projected =
            super::super::quad_sampler::fold(&program, options.ps_input_addr, options.wave64)?;
        Ok(projected
            .iter()
            .flat_map(|i| i.raw[..i.words()].iter().copied())
            .collect())
    }

    pub(in super::super) fn from_recipe(
        code: &[u32],
        options: &Options,
        node: usize,
        row: usize,
        recipe: SamplerRecipe,
    ) -> Result<Self, String> {
        emit_recipe(code.to_vec(), options, node, row, recipe)
    }
}

fn emit_recipe(
    code: Vec<u32>,
    options: &Options,
    node: usize,
    row: usize,
    recipe: SamplerRecipe,
) -> Result<CheckedSampler, String> {
    let mut graph = scalar::Graph::default();
    let mut ids = Vec::<u32>::new();
    for value in recipe.values {
        let id = match value {
            SamplerValue::Checked { site, word } => 33 + 16 * site + word,
            SamplerValue::Scalar {
                inst,
                output,
                inputs,
            } => {
                let mut state = State([Source::default(); 108], true);
                for (reg, id) in inputs {
                    state.0[reg as usize].id = ids[id];
                }
                if !graph.step(&inst, &mut state, &mut None, !options.wave64)? {
                    return Err("checked sampler unsupported arithmetic".into());
                }
                state.read(output)?.id
            }
        };
        ids.push(id);
    }
    let outputs = recipe.outputs.map(|i| ids[i]);
    for id in outputs {
        graph.require(id);
    }
    let mut callback = String::new();
    graph
        .emit_named(&mut callback, &format!("checked_eval{row}"))
        .map_err(|_| "checked sampler callback")?;
    writeln!(callback, "static bool checked_sampler{row}(const void *data, bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t out[4]) {{").unwrap();
    callback.push_str("    uint32_t words[4];\n");
    for (n, id) in outputs.iter().enumerate() {
        if *id >= scalar::BASE {
            writeln!(
                callback,
                "    if (!checked_eval{row}({id}u, data, read_word, &words[{n}])) return false;"
            )
            .unwrap();
        } else {
            writeln!(
                callback,
                "    if (!read_word(data, {id}u, &words[{n}])) return false;"
            )
            .unwrap();
        }
    }
    callback
        .push_str("    for (unsigned j = 0; j < 4; ++j) out[j] = words[j];\n    return true;\n}\n");
    Ok(CheckedSampler {
        code,
        node,
        sites: recipe.sites,
        callback,
    })
}
