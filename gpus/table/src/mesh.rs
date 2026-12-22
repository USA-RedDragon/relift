//! The task and mesh pipelines of a game's NVN programs (NVN and Switch 2
//! specific).
//!
//! A task or mesh program's pipeline state (workgroup size, payload size,
//! output limits and topology, the primitive SPH) is not in its code but in
//! the GLSLC header NVN takes beside it, which the scan of the game's files
//! keeps in `meshes.json` (see `relift_switch_shaders`). [`Pipelines`] pairs
//! each program of the file with the pipeline it runs in, for the host the
//! table is built for, and gives the translator's options of every program
//! the pipeline reaches: the task and mesh programs, and the fragment
//! program, which the back end decides how it reads the primitive's
//! outputs.
//!
//! A compute back end draw needs two modules the programs do not hold, the
//! scan of the task counts and the vertex program that draws the records
//! ([`helpers`]); they go in the table under keys made from the mesh
//! program's own.

use std::collections::HashMap;

use relift_gpu_nv::translate::mesh_fallback::{indexed, mesh_record_words, scan, vertex};
use relift_gpu_nv::translate::{
    HostProfile, MeshPath, MeshPipeline, MeshTopology, Options, mesh_components,
};

use crate::pack::Programs;
use crate::{BoxError, hex_key};

/// Where a program is in a task and mesh pipeline.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Role {
    Task,
    Mesh,
    Fragment,
}

/// What the runtime needs to draw a pipeline's programs, besides the
/// programs.
#[derive(Clone, Debug)]
pub(crate) struct Shape {
    /// The pipeline, with what the back end and the fragment program agree
    /// on (`MeshPipeline::for_host`).
    pub pipeline: MeshPipeline,
    /// The mesh program's SPH.
    pub sph: [u32; 32],
}

/// A program of a pipeline.
#[derive(Clone, Debug)]
pub(crate) struct Member {
    pub role: Role,
    pub shape: Shape,
}

/// Every program of the pipelines in a folder, by key.
#[derive(Default)]
pub(crate) struct Pipelines {
    members: HashMap<[u8; 32], Member>,
    pub(crate) variants: crate::Variants,
}

fn unhex(s: &str) -> Option<Vec<u8>> {
    (0..s.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(s.get(i..i + 2)?, 16).ok())
        .collect()
}

fn signature(p: &MeshPipeline, sph: &[u32; 32]) -> Vec<u8> {
    let mut state = b"msh1".to_vec();
    state.extend((p.task_lanes as u16).to_le_bytes());
    state.extend((p.mesh_lanes as u16).to_le_bytes());
    state.extend((p.payload_bytes as u16).to_le_bytes());
    state.push(match p.topology {
        MeshTopology::Points => 1,
        MeshTopology::Lines => 2,
        MeshTopology::Triangles => 3,
    });
    state.extend((p.max_vertices as u16).to_le_bytes());
    state.extend((p.max_primitives as u16).to_le_bytes());
    state.push(u8::from(p.primitive_sph.is_some()));
    for word in sph.iter().chain(p.primitive_sph.iter().flatten()) {
        state.extend(word.to_le_bytes());
    }
    state
}

#[derive(serde::Deserialize)]
struct Scan {
    task: Option<String>,
    task_glslc: Option<String>,
    mesh: Option<String>,
    mesh_glslc: Option<String>,
    primitive_sph: Option<String>,
    fragment: Option<String>,
}

impl Pipelines {
    /// The pipelines the scan's `meshes.json` of `programs` names, for `host`. A pipeline whose
    /// mesh program the folder lacks, or whose state the translation does
    /// not take, is left out (its programs then translate with the
    /// defaults, or fail as they do).
    ///
    /// # Errors
    ///
    /// The file cannot be read as JSON.
    pub(crate) fn read(programs: &Programs, host: &HostProfile) -> Result<Pipelines, BoxError> {
        let mut out = Pipelines::default();
        let bytes = programs.meshes();
        if bytes.is_empty() {
            return Ok(out);
        }
        for (i, e) in crate::sidecar::<Scan>(bytes, crate::MESHES)?
            .into_iter()
            .enumerate()
        {
            let invalid = |field: &str| format!("{}[{i}]: invalid {field}", crate::MESHES);
            let id = |s: &str| hex_key(&format!("{s}.bin")).ok_or_else(|| invalid("stage key"));
            let data = |s: &str| unhex(s).ok_or_else(|| invalid("header hex"));
            let task = e.task.as_deref().map(id).transpose()?;
            let fragment = e.fragment.as_deref().map(id).transpose()?;
            let mesh = e.mesh.as_deref().map(id).transpose()?;
            let th = e.task_glslc.as_deref().map(data).transpose()?;
            let mh = e.mesh_glslc.as_deref().map(data).transpose()?;
            let prim = e.primitive_sph.as_deref().map(data).transpose()?;
            if task.is_some() != th.is_some() || mesh.is_some() != mh.is_some() {
                return Err(invalid("stage/header pair").into());
            }
            let (Some(mesh_key), Some(header)) = (mesh, mh) else {
                if task.is_some() && prim.is_none() {
                    continue;
                }
                return Err(invalid("mesh").into());
            };
            let p = MeshPipeline::from_headers(th.as_deref(), &header, prim.as_deref())
                .ok_or_else(|| invalid("pipeline headers"))?;
            let Some(code) = programs.code(&mesh_key)? else {
                continue;
            };
            let prog = relift_gpu_sm86::program::parse(&code);
            let sph = prog.sph.ok_or_else(|| invalid("mesh SPH"))?.words;
            let unpaired = if task.is_some() {
                MeshPipeline::from_headers(None, &header, prim.as_deref())
            } else {
                None
            };
            for (task, p) in std::iter::once((task, p)).chain(unpaired.map(|p| (None, p))) {
                let (_, pipeline) = p.for_host(host, &sph).map_err(|e| invalid(&e.0))?;
                let state = signature(&p, &sph);
                let shape = Shape { pipeline, sph };
                for (key, role) in [
                    (task, Role::Task),
                    (mesh, Role::Mesh),
                    (fragment, Role::Fragment),
                ] {
                    if let Some(k) = key {
                        let id = crate::variant_key(&k, &state);
                        out.variants.entry(k).or_default().insert(id);
                        out.members.entry(id).or_insert_with(|| Member {
                            role,
                            shape: shape.clone(),
                        });
                    }
                }
            }
        }
        Ok(out)
    }

    /// The pipeline member `key` is, if any.
    pub(crate) fn member(&self, key: &[u8; 32]) -> Option<&Member> {
        self.members.get(key)
    }

    /// The translation options of program `key`: the defaults, with its
    /// pipeline when it is in one.
    pub(crate) fn options(&self, key: &[u8; 32]) -> Options {
        let mut o = Options::default();
        if let Some(m) = self.members.get(key) {
            o.pipeline.mesh = m.shape.pipeline.clone();
        }
        o
    }
}

/// The interface record of a task or mesh program: the stage (6 or 7),
/// whether the native back end draws it (else the compute one), whether
/// the compute back end's draw is indexed, whether the first task may come
/// from the push constants' array by `DrawIndex` (bit 10, the translation's
/// `Interface::first_task_array`), the guest workgroups per compute
/// workgroup, and the topology (1 points, 2 lines, 3 triangles).
pub(crate) const RECORD_MESH: u32 = 4;
/// The interface record of the limits of a pipeline: the vertices and
/// primitives a mesh workgroup outputs, and the stage buffer's words.
pub(crate) const RECORD_MESH_LIMITS: u32 = 5;
/// The interface record of the compute back end's buffers: the words of a
/// mesh record, the words of a mesh's indices, and the workgroup sizes of
/// the task (low half) and mesh (high half) programs.
pub(crate) const RECORD_MESH_RECORD: u32 = 6;

/// The records of a task or mesh program `m` translated for back end `path`
/// with `mesh_slots`, reading an indirect draw's first tasks by `DrawIndex`
/// when `first_tasks`.
pub(crate) fn records(
    m: &Member,
    path: MeshPath,
    mesh_slots: u32,
    first_tasks: bool,
) -> Vec<[u32; 4]> {
    let p = &m.shape.pipeline;
    let stage = match m.role {
        Role::Task => 6,
        Role::Mesh => 7,
        Role::Fragment => return Vec::new(),
    };
    let components = mesh_components(&m.shape.sph).map_or(0, |c| c.len() as u32);
    let topology = match p.topology {
        MeshTopology::Points => 1,
        MeshTopology::Lines => 2,
        MeshTopology::Triangles => 3,
    };
    let native = path == MeshPath::Native;
    vec![
        [
            RECORD_MESH,
            stage
                | u32::from(native) << 8
                | u32::from(indexed(p)) << 9
                | u32::from(first_tasks) << 10,
            mesh_slots,
            topology,
        ],
        [
            RECORD_MESH_LIMITS,
            p.max_vertices,
            p.max_primitives,
            p.payload_words(),
        ],
        [
            RECORD_MESH_RECORD,
            mesh_record_words(p, components),
            p.index_words(),
            p.task_lanes | p.mesh_lanes << 16,
        ],
    ]
}

/// The key of a helper module of mesh program `key`.
fn helper_key(kind: &[u8], key: &[u8; 32]) -> [u8; 32] {
    let mut b = kind.to_vec();
    b.extend_from_slice(key);
    crate::sha256(&b)
}

/// What the key of the scan of the task counts of mesh program `key` is
/// the SHA-256 of, ahead of `key`.
const SCAN: &[u8] = b"relift mesh scan";
/// What the key of the vertex program that draws the records of mesh
/// program `key` is the SHA-256 of, ahead of `key`.
const VERTEX: &[u8] = b"relift mesh vertex";

/// A helper module: its key and SPIR-V words.
pub(crate) type Helper = ([u8; 32], Vec<u32>);

/// The helper modules of the compute back end's draw of mesh program
/// `key`, translated for `host` with `mesh_slots`: the scan and the
/// vertex program, by key.
pub(crate) fn helpers(
    key: &[u8; 32],
    m: &Member,
    host: &HostProfile,
    mesh_slots: u32,
) -> Result<Vec<Helper>, String> {
    let words = vertex(&m.shape.pipeline, &m.shape.sph).map_err(|e| e.0)?;
    Ok(vec![
        (helper_key(SCAN, key), scan(host, mesh_slots)),
        (helper_key(VERTEX, key), words),
    ])
}
