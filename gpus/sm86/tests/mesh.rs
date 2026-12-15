//! Task and mesh programs: the SASS the NVIDIA driver built for the
//! known-answer cases of `kat/mesh` (tests/kat/mesh.txt), whose native and
//! compute translations kat/mesh/kat.py drew on an RTX 3090 identical to
//! the driver's own image, word for word. Here each program is translated
//! for every host preset and both back ends and validated; the back end a
//! host takes follows its mesh shader limits.

mod common;

use common::{translate_with, validate};
use relift_gpu_nv::program::{Program, Stage};
use relift_gpu_nv::translate::mesh_fallback::{
    indexed, mesh_record_words, scan, scan_lanes, vertex,
};
use relift_gpu_nv::translate::{
    HostProfile, MeshLimits, MeshPath, MeshPipeline, MeshTopology, Options, mesh_components,
};

struct Case {
    name: String,
    pipe: MeshPipeline,
    programs: Vec<(String, Program)>,
}

fn hex(s: &str) -> Vec<u8> {
    (0..s.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(&s[i..i + 2], 16).expect("hex"))
        .collect()
}

fn cases() -> Vec<Case> {
    let text = include_str!("kat/mesh.txt");
    let mut out: Vec<Case> = Vec::new();
    for line in text.lines() {
        let (kind, rest) = line.split_once(' ').expect("kat line");
        match kind {
            "case" => out.push(Case {
                name: rest.into(),
                pipe: MeshPipeline::default(),
                programs: Vec::new(),
            }),
            "pipeline" => {
                let p = &mut out.last_mut().expect("case").pipe;
                for kv in rest.split(' ') {
                    let (k, v) = kv.split_once('=').expect("key=value");
                    let n = || v.parse::<u32>().expect("number");
                    match k {
                        "max_vertices" => p.max_vertices = n(),
                        "max_primitives" => p.max_primitives = n(),
                        "task_lanes" => p.task_lanes = n(),
                        "mesh_lanes" => p.mesh_lanes = n(),
                        "payload_bytes" => p.payload_bytes = n(),
                        "primitive_id_location" => p.primitive_id_location = Some(n()),
                        "fragment_per_primitive" => p.fragment_per_primitive = u64::from(n()),
                        "topology" => {
                            p.topology = match v {
                                "point" => MeshTopology::Points,
                                "line" => MeshTopology::Lines,
                                _ => MeshTopology::Triangles,
                            }
                        }
                        "primitive_sph" => {
                            let b = hex(v);
                            let mut w = [0u32; 32];
                            for (k, x) in w.iter_mut().enumerate() {
                                *x = u32::from_le_bytes(b[4 * k..4 * k + 4].try_into().unwrap());
                            }
                            p.primitive_sph = Some(w);
                        }
                        _ => panic!("pipeline key {k}"),
                    }
                }
            }
            "program" => {
                let (k, h) = rest.split_once(' ').expect("program kind");
                let c = out.last_mut().expect("case");
                c.programs
                    .push((k.into(), relift_gpu_sm86::program::parse(&hex(h))));
            }
            "answer" => {}
            _ => panic!("kat line {kind}"),
        }
    }
    out
}

fn options(host: HostProfile, pipe: &MeshPipeline, compute: bool) -> Options {
    let mut o = Options {
        host,
        mesh_compute: compute,
        ..Options::default()
    };
    o.pipeline.mesh = pipe.clone();
    o
}

#[test]
fn radv_mesh_reads_skip_the_graphics_pool_walk() {
    let case = cases().into_iter().find(|c| c.name == "ext-cull").unwrap();
    let load = relift_gpu_sm86::program::parse(&hex("817903020400000000891e0000a20e00"));
    for (kind, mut p) in case.programs {
        if kind == "frag" {
            continue;
        }
        p.code.insert(0, load.code[0].clone());
        for compute in [false, true] {
            let s = translate_with(&p, &options(HostProfile::radv(), &case.pipe, compute)).unwrap();
            assert!(
                s.interface.global_memory && s.interface.unranged_loads,
                "{kind}"
            );
            assert!(!s.interface.pools, "{kind}");
        }
    }
}

#[test]
fn the_cases_have_their_stages() {
    let cases = cases();
    assert_eq!(cases.len(), 7);
    for c in &cases {
        for (k, p) in &c.programs {
            let want = match k.as_str() {
                "task" => Stage::Task,
                "mesh" => Stage::Mesh,
                _ => Stage::Fragment,
            };
            assert_eq!(p.stage(), want, "{} {k}", c.name);
        }
        let task = c.programs.iter().any(|(k, _)| k == "task");
        let mesh = &c.programs.iter().find(|(k, _)| k == "mesh").unwrap().1;
        assert_eq!(mesh.after_task(), task, "{}", c.name);
    }
}

/// A program is exact, or on a host without maximal reconvergence inexact
/// only for warp operations after divergent control flow.
fn exact_or_unreconverged(host: &HostProfile, inexact: &[String]) -> bool {
    inexact.is_empty()
        || (!host.maximal_reconvergence
            && inexact
                .iter()
                .all(|r| r.ends_with(": no maximal reconvergence")))
}

#[test]
fn every_case_translates_on_every_host_and_back_end() {
    for c in cases() {
        for host in HostProfile::presets() {
            for compute in [false, true] {
                let native = !compute && host.mesh_shader.is_some();
                for (k, p) in &c.programs {
                    let o = options(host.clone(), &c.pipe, compute);
                    let s = translate_with(p, &o)
                        .unwrap_or_else(|e| panic!("{} {k} on {}: {e}", c.name, host.name));
                    if k == "frag" {
                        continue;
                    }
                    let want = if native {
                        MeshPath::Native
                    } else {
                        MeshPath::Compute
                    };
                    assert_eq!(
                        s.interface.host.mesh, want,
                        "{} {k} on {}",
                        c.name, host.name
                    );
                    assert!(
                        exact_or_unreconverged(&host, &s.interface.host.inexact),
                        "{} {k} on {}: {:?}",
                        c.name,
                        host.name,
                        s.interface.host.inexact
                    );
                }
            }
        }
    }
}

#[test]
fn the_compute_back_end_helpers_validate() {
    for c in cases() {
        let mesh = &c.programs.iter().find(|(k, _)| k == "mesh").unwrap().1;
        let sph = mesh.sph.as_ref().unwrap().words;
        validate(&scan(&HostProfile::default(), 1));
        validate(&scan(&HostProfile::default(), 4));
        validate(&scan(&HostProfile::minimal(), 1));
        validate(&vertex(&c.pipe, &sph).unwrap_or_else(|e| panic!("{}: {e}", c.name)));
    }
}

/// Only pipelines with per-primitive outputs, which every vertex of a
/// primitive must carry, draw the compute back end without indices.
#[test]
fn pipelines_without_per_primitive_outputs_draw_indexed() {
    let mut listed: Vec<String> = cases()
        .into_iter()
        .filter(|c| !indexed(&c.pipe))
        .map(|c| c.name)
        .collect();
    listed.sort();
    assert_eq!(listed, ["ext-cull", "nv-prim"]);
}

/// The `LocalSize` x of a module's entry point.
fn local_size(words: &[u32]) -> u32 {
    instructions(words)
        .iter()
        .find(|(o, w)| *o == 16 && w[2] == 17)
        .map(|(_, w)| w[3])
        .expect("a LocalSize execution mode")
}

/// A host whose warp operations keep to 32-lane clusters of a subgroup
/// runs two or four guest workgroups per workgroup when asked; a host
/// that emulates warps in workgroup memory runs one.
#[test]
fn the_compute_back_end_packs_guest_workgroups_where_warps_allow() {
    for c in cases() {
        for (k, p) in &c.programs {
            if k == "frag" {
                continue;
            }
            for (host, slots, want) in [
                (HostProfile::adreno(), 2, 2),
                (HostProfile::adreno(), 4, 4),
                (HostProfile::nvidia(), 4, 4),
                (HostProfile::lavapipe(), 4, 1),
                (HostProfile::adreno(), 1, 1),
            ] {
                let mut o = options(host.clone(), &c.pipe, true);
                o.mesh_slots = slots;
                let s = translate_with(p, &o).unwrap();
                validate(&s.spirv);
                assert!(exact_or_unreconverged(&host, &s.interface.host.inexact));
                let tag = format!("{} {k} on {} asking {slots}", c.name, host.name);
                let lanes = if k == "task" {
                    c.pipe.task_lanes
                } else {
                    c.pipe.mesh_lanes
                };
                let size = if want == 1 { lanes } else { 32 * want };
                assert_eq!(s.interface.mesh_slots, want, "{tag}");
                assert_eq!(local_size(&s.spirv), size, "{tag}");
            }
        }
    }
}

/// A mesh record holds the declared maximum of vertices and primitives
/// per output row, not the stage buffer's blocks of 32, and an indexed
/// draw's record holds no count or indices (they go to the index region).
#[test]
fn mesh_records_are_sized_from_the_declared_maximums() {
    let want = [
        ("ext-cull", 1 + 40 * 3 + 48 * 10 + 40 * 3),
        ("nv-lines", 50 * 8),
        ("nv-prim", 1 + 20 * 3 + 40 * 8 + 20 * 5),
        ("nv-small", 3 * 8),
    ];
    for (name, words) in want {
        let c = cases().into_iter().find(|c| c.name == name).unwrap();
        let mesh = &c.programs.iter().find(|(k, _)| k == "mesh").unwrap().1;
        let n = mesh_components(&mesh.sph.as_ref().unwrap().words)
            .unwrap()
            .len() as u32;
        assert_eq!(mesh_record_words(&c.pipe, n), words, "{name}");
    }
}

#[test]
fn a_mesh_host_takes_the_compute_back_end_when_forced_or_short_of_limits() {
    let c = cases().into_iter().find(|c| c.name == "nv-multi").unwrap();
    let mesh = &c.programs.iter().find(|(k, _)| k == "mesh").unwrap().1;
    let path = |host: HostProfile, compute: bool| {
        let o = options(host, &c.pipe, compute);
        translate_with(mesh, &o).unwrap().interface.host.mesh
    };
    assert_eq!(path(HostProfile::nvidia(), false), MeshPath::Native);
    assert_eq!(path(HostProfile::nvidia(), true), MeshPath::Compute);
    assert_eq!(path(HostProfile::moltenvk(), false), MeshPath::Compute);
    let small = HostProfile {
        mesh_shader: Some(MeshLimits {
            max_mesh_output_vertices: 32,
            ..MeshLimits::NVIDIA
        }),
        ..HostProfile::nvidia()
    };
    assert_eq!(path(small, false), MeshPath::Compute);
}

#[test]
fn the_pipeline_comes_from_the_glslc_headers() {
    let mut mesh = vec![0u8; 0xe0];
    mesh[0x56] = 7;
    mesh[0x58..0x5c].copy_from_slice(&0x0080_0020u32.to_le_bytes());
    mesh[0x5c..0x60].copy_from_slice(&0x0301_0000u32.to_le_bytes());
    mesh[0x60..0x64].copy_from_slice(&0x0020_0060u32.to_le_bytes());
    mesh[0x64..0x68].copy_from_slice(&0x10u32.to_le_bytes());
    mesh[0x68..0x6c].copy_from_slice(&0x80u32.to_le_bytes());
    let mut task = vec![0u8; 0xe0];
    task[0x56] = 6;
    task[0x58..0x5c].copy_from_slice(&0x0c80_0010u32.to_le_bytes());
    let mut code = vec![0u8; 0x90];
    code[0x10] = 0x81;
    let p = MeshPipeline::from_glslc(Some(&task), &mesh, &code).unwrap();
    assert_eq!((p.max_vertices, p.max_primitives), (0x60, 0x20));
    assert_eq!(p.topology, MeshTopology::Triangles);
    assert_eq!((p.mesh_lanes, p.task_lanes, p.payload_bytes), (32, 16, 128));
    assert_eq!(p.primitive_sph.unwrap()[0], 0x81);
    task[0x56] = 7;
    assert!(MeshPipeline::from_glslc(Some(&task), &mesh, &code).is_none());
}

/// The instructions of a SPIR-V module: opcode and words.
fn instructions(words: &[u32]) -> Vec<(u16, &[u32])> {
    let mut out = Vec::new();
    let mut i = 5;
    while i < words.len() {
        let n = (words[i] >> 16) as usize;
        out.push((words[i] as u16, &words[i..i + n]));
        i += n;
    }
    out
}

/// The workgroup variables the entry point of a compute back end program
/// stores zeros into before it calls the guest, and those it copies word
/// for word into the storage buffer after.
fn zeroed_and_copied(words: &[u32]) -> (Vec<u32>, Vec<u32>) {
    let ins = instructions(words);
    let entry = ins
        .iter()
        .find(|(o, _)| *o == 15)
        .map(|(_, w)| w[2])
        .unwrap();
    let zeros: Vec<u32> = ins
        .iter()
        .filter(|(o, w)| *o == 43 && w[3] == 0)
        .map(|(_, w)| w[2])
        .collect();
    let class: std::collections::HashMap<u32, u32> = ins
        .iter()
        .filter(|(o, _)| *o == 59)
        .map(|(_, w)| (w[2], w[3]))
        .collect();
    let start = ins
        .iter()
        .position(|(o, w)| *o == 54 && w[2] == entry)
        .unwrap();
    let body = &ins[start..];
    let end = body.iter().position(|(o, _)| *o == 56).unwrap();
    let body = &body[..end];
    let call = body.iter().position(|(o, _)| *o == 57).unwrap();
    let mut chain = std::collections::HashMap::new();
    let mut loaded = std::collections::HashMap::new();
    let (mut zeroed, mut copied) = (Vec::new(), Vec::new());
    for (k, (o, w)) in body.iter().enumerate() {
        match *o {
            65 => {
                chain.insert(w[2], w[3]);
            }
            61 => {
                if let Some(&v) = chain.get(&w[3]) {
                    loaded.insert(w[2], v);
                }
            }
            62 => {
                let Some(&to) = chain.get(&w[1]) else {
                    continue;
                };
                if k < call && class.get(&to) == Some(&4) && zeros.contains(&w[2]) {
                    zeroed.push(to);
                }
                if k > call
                    && class.get(&to) == Some(&12)
                    && let Some(&from) = loaded.get(&w[2])
                    && class.get(&from) == Some(&4)
                {
                    copied.push(from);
                }
            }
            _ => {}
        }
    }
    (zeroed, copied)
}

/// Workgroup memory starts undefined, so the compute back end zeroes the
/// stage buffers a task or mesh record copies: a program that leaves
/// outputs unwritten stores the same record on every host.
#[test]
fn the_compute_back_end_zeroes_the_stage_buffers_its_records_copy() {
    for c in cases() {
        for (k, p) in &c.programs {
            if k == "frag" {
                continue;
            }
            for host in HostProfile::presets() {
                let s = translate_with(p, &options(host.clone(), &c.pipe, true)).unwrap();
                let (zeroed, copied) = zeroed_and_copied(&s.spirv);
                assert!(!copied.is_empty(), "{} {k} on {}", c.name, host.name);
                for v in copied {
                    assert!(
                        zeroed.contains(&v),
                        "{} {k} on {}: %{v} is copied but not zeroed",
                        c.name,
                        host.name
                    );
                }
            }
        }
    }
}

/// What each store to `CullPrimitiveEXT` writes: `Some(constant)` for an
/// `OpConstantTrue` or `OpConstantFalse`, `None` for a computed bool.
fn cull_stores(words: &[u32]) -> Vec<Option<bool>> {
    let ins = instructions(words);
    let consts: std::collections::HashMap<u32, bool> = ins
        .iter()
        .filter(|(o, _)| *o == 41 || *o == 42)
        .map(|(o, w)| (w[2], *o == 41))
        .collect();
    let var = ins
        .iter()
        .find(|(o, w)| *o == 71 && w[2] == 11 && w[3] == 5299)
        .map(|(_, w)| w[1])
        .expect("a CullPrimitiveEXT variable");
    let ptrs: Vec<u32> = ins
        .iter()
        .filter(|(o, w)| *o == 65 && w[3] == var)
        .map(|(_, w)| w[2])
        .collect();
    ins.iter()
        .filter(|(o, w)| *o == 62 && ptrs.contains(&w[1]))
        .map(|(_, w)| consts.get(&w[2]).copied())
        .collect()
}

/// lavapipe's LLVM back end aborts on a computed `CullPrimitiveEXT`, so its
/// profile stores constants under a branch; the other mesh hosts store the
/// bool directly.
#[test]
fn lavapipe_writes_the_cull_flag_with_constant_stores() {
    let c = cases().into_iter().find(|c| c.name == "ext-cull").unwrap();
    let mesh = &c.programs.iter().find(|(k, _)| k == "mesh").unwrap().1;
    let stores = |host: HostProfile| {
        let s = translate_with(mesh, &options(host, &c.pipe, false)).unwrap();
        assert_eq!(s.interface.host.mesh, MeshPath::Native);
        cull_stores(&s.spirv)
    };
    let lvp = stores(HostProfile::lavapipe());
    assert_eq!(lvp, [Some(true), Some(false)]);
    let nv = stores(HostProfile::nvidia());
    assert_eq!(nv, [None]);
}

/// The ids of the variables decorated `BuiltIn b`.
fn builtin_vars(words: &[u32], b: u32) -> Vec<u32> {
    instructions(words)
        .iter()
        .filter(|(o, w)| *o == 71 && w[2] == 11 && w[3] == b)
        .map(|(_, w)| w[1])
        .collect()
}

/// The `Offset` decorations of the push constant block's members.
fn push_offsets(words: &[u32]) -> Vec<u32> {
    let ins = instructions(words);
    let push_ptrs: Vec<u32> = ins
        .iter()
        .filter(|(o, w)| *o == 32 && w[2] == 9)
        .map(|(_, w)| w[3])
        .collect();
    let mut offs: Vec<(u32, u32)> = ins
        .iter()
        .filter(|(o, w)| *o == 72 && push_ptrs.contains(&w[1]) && w[3] == 35)
        .map(|(_, w)| (w[2], w[4]))
        .collect();
    offs.sort();
    offs.into_iter().map(|(_, off)| off).collect()
}

/// On the native back end with buffer device addresses, the stage that
/// starts the draw (task, or mesh without task) adds the u32 at the push
/// constants' first-task address plus 4 * `DrawIndex` to c[0]'s first task
/// (an indirect draw on the device), and only it reads `DrawIndex`; a host
/// without buffer device addresses, and the compute back end, keep c[0]
/// alone.
#[test]
fn native_root_stages_read_the_first_task_by_draw_index() {
    const DRAW_INDEX: u32 = 4426;
    for c in cases() {
        let task = c.programs.iter().any(|(k, _)| k == "task");
        for (k, p) in &c.programs {
            if k == "frag" {
                continue;
            }
            let root = k == "task" || !task;
            let s = translate_with(p, &options(HostProfile::nvidia(), &c.pipe, false)).unwrap();
            validate(&s.spirv);
            let tag = format!("{} {k}", c.name);
            assert_eq!(s.interface.host.mesh, MeshPath::Native, "{tag}");
            assert!(s.interface.first_task_array, "{tag}");
            let reads = !builtin_vars(&s.spirv, DRAW_INDEX).is_empty();
            assert_eq!(reads, root, "{tag}");
            if reads {
                assert_eq!(
                    push_offsets(&s.spirv),
                    [
                        0,
                        4,
                        8,
                        12,
                        16,
                        24,
                        relift_gpu_nv::translate::PUSH_FIRST_TASKS
                    ],
                    "{tag}"
                );
            }
            let no_bda = HostProfile {
                bda: false,
                ..HostProfile::nvidia()
            };
            let s = translate_with(p, &options(no_bda, &c.pipe, false)).unwrap();
            validate(&s.spirv);
            assert!(!s.interface.first_task_array, "{tag}");
            assert!(builtin_vars(&s.spirv, DRAW_INDEX).is_empty(), "{tag}");
            let s = translate_with(p, &options(HostProfile::nvidia(), &c.pipe, true)).unwrap();
            assert!(!s.interface.first_task_array, "{tag}");
            assert!(builtin_vars(&s.spirv, DRAW_INDEX).is_empty(), "{tag}");
        }
    }
}

/// The scan pass is as wide as the host allows, up to 512 invocations, and
/// the compute back end takes the host's guest workgroups per workgroup
/// unless asked for others, never more than the host's workgroup holds.
#[test]
fn the_compute_back_end_follows_the_host_limits() {
    assert_eq!(scan_lanes(&HostProfile::nvidia()), 512);
    assert_eq!(scan_lanes(&HostProfile::minimal()), 128);
    let narrow = HostProfile {
        max_workgroup_size: [96, 96, 64],
        ..HostProfile::nvidia()
    };
    assert_eq!(scan_lanes(&narrow), 64);
    for (lanes, host) in [(512, HostProfile::nvidia()), (128, HostProfile::minimal())] {
        let words = scan(&host, 1);
        validate(&words);
        assert_eq!(local_size(&words), lanes, "{}", host.name);
    }
    let tiny = HostProfile {
        max_workgroup_invocations: 32,
        ..HostProfile::adreno()
    };
    for c in cases() {
        for (k, p) in &c.programs {
            if k == "frag" {
                continue;
            }
            for host in [
                HostProfile::adreno(),
                HostProfile::nvidia(),
                HostProfile::lavapipe(),
            ] {
                let taken = |slots: u32| {
                    let mut o = options(host.clone(), &c.pipe, true);
                    o.mesh_slots = slots;
                    translate_with(p, &o).unwrap().interface.mesh_slots
                };
                let tag = format!("{} {k} on {}", c.name, host.name);
                assert_eq!(taken(0), taken(host.mesh_slots), "{tag}");
            }
            let mut o = options(tiny.clone(), &c.pipe, true);
            o.mesh_slots = 2;
            let s = translate_with(p, &o).unwrap();
            assert_eq!(s.interface.mesh_slots, 1, "{} {k}", c.name);
        }
    }
    assert_eq!(HostProfile::adreno().mesh_slots, 2);
}

/// Atomics of a task program at a c[0] doubleword plus a doubleword of bank 1
/// (a culling counter) record the bytes they reach past that sum, as a compute
/// program's do, on every host and back end: the program writes only those, so
/// work that reads other memory after it need not wait for it.
#[test]
fn task_atomics_at_a_base_plus_a_bank_word_record_their_range() {
    let c = cases()
        .into_iter()
        .find(|c| c.name == "ext-cull")
        .expect("ext-cull");
    let task = include_str!("kat/mesh.txt")
        .lines()
        .skip_while(|l| *l != "case ext-cull")
        .find_map(|l| l.strip_prefix("program task "))
        .expect("the ext-cull task program");
    let mut b = hex(task)[..relift_gpu_nv::program::SPH_SIZE].to_vec();
    for w in [
        "82780600010000000000000000e20f00", // UMOV UR6, 0x1
        "b97a040000004000000a000000e40f00", // ULDC.64 UR4, c[0x1][0x0]
        "b97a080000240000000a000000c40f00", // ULDC.64 UR8, c[0x0][0x90]
        "a57204060800000004008e0f00e40f00", // UIMAD.WIDE.U32 UR4, UR6, UR8, UR4
        "a4720606090000003f028e0f00c60f00", // UIMAD UR6, UR6, UR9, URZ
        "90720605060000003fe0ff0f00e20f00", // UIADD3 UR6, UR5, UR6, URZ
        "027c070006000000000f000800d00f00", // MOV R7, UR6
        "027c060004000000000f000800c41f00", // MOV R6, UR4
        "8e7900060bf4ffff00e1100100e20100", // RED.E.MAX [R6+-0xc]
    ] {
        b.extend(hex(w));
    }
    b.extend(hex("4d790000000000000000800300c00f00")); // EXIT
    b.extend(hex("47790000f0ffffffffff830300c00f00")); // BRA self
    let p = relift_gpu_sm86::program::parse(&b);
    assert_eq!(p.stage(), Stage::Task);
    for host in HostProfile::presets() {
        for compute in [false, true] {
            let s = translate_with(&p, &options(host.clone(), &c.pipe, compute))
                .unwrap_or_else(|e| panic!("{}: {e}", host.name));
            let i = &s.interface;
            assert!(i.global_store, "{}", host.name);
            assert!(
                !i.unranged_stores,
                "{} {compute}: {:?}",
                host.name, i.store_ranges
            );
            let r: Vec<_> = i
                .store_ranges
                .iter()
                .map(|(s, &r)| (s.c0, s.bank, s.offset, r))
                .collect();
            assert_eq!(
                r,
                vec![(0x90, 1, 0, (-0xc - 3, -0xc + 15))],
                "{} {compute}",
                host.name
            );
        }
    }
}
