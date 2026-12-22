//! The task and mesh pipelines of a `relift-shaders scan` directory
//! (`meshes.json`), so that task and mesh programs translate with their
//! pipeline as relift translates them.

use relift_gpu_nv::translate::{MeshPipeline, Options};
use std::collections::HashMap;
use std::path::Path;

fn unhex(s: &str) -> Option<Vec<u8>> {
    (0..s.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(s.get(i..i + 2)?, 16).ok())
        .collect()
}

/// The pipeline of every task and mesh program that `meshes.json` in `dir`
/// pairs, by SHA-256 (hex); the first pipeline a program is in wins. Empty
/// without a `meshes.json`.
pub fn read(dir: &Path) -> HashMap<String, MeshPipeline> {
    let mut out = HashMap::new();
    let path = dir.join("meshes.json");
    let Ok(b) = std::fs::read(&path) else {
        return out;
    };
    let v: serde_json::Value =
        serde_json::from_slice(&b).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
    for e in v.as_array().into_iter().flatten() {
        let bytes = |k: &str| e.get(k).and_then(|x| x.as_str()).and_then(unhex);
        let Some(mesh) = bytes("mesh_glslc") else {
            continue;
        };
        let Some(p) = MeshPipeline::from_headers(
            bytes("task_glslc").as_deref(),
            &mesh,
            bytes("primitive_sph").as_deref(),
        ) else {
            continue;
        };
        for k in ["task", "mesh"] {
            if let Some(sha) = e.get(k).and_then(|x| x.as_str()) {
                out.entry(sha.to_string()).or_insert_with(|| p.clone());
            }
        }
    }
    out
}

/// The translation options for program `sha`: `base`, with its pipeline
/// when it is a task or mesh program.
pub fn options(base: &Options, pipelines: &HashMap<String, MeshPipeline>, sha: &str) -> Options {
    let mut o = base.clone();
    if let Some(p) = pipelines.get(sha) {
        o.pipeline.mesh = p.clone();
    }
    o
}
