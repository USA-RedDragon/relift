use super::common::*;
use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

fn repacked(vertices: u32, allocation: u32, extra: Vec<u32>) -> Result<Vec<u32>, String> {
    let mut o = Options::compute_wave(0, [vertices, 1, 1], 0, 0);
    o.stage = Stage::Geometry;
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let code = prog(&[
        sop1(4, EXEC_LO, int(1)),
        sop1(4, EXEC_LO, int(-1)),
        vop1(1, 9, 242),
        sop1(4, EXEC_LO, int(63)),
        vop2(26, 1, int(2), 5),
        vec![0xd8340000, 0x501],
        sopp(12, 0),
        sopp(10, 0),
        sop1(4, EXEC_LO, int(7)),
        vec![0xd8d8000c, 0x02000001],
        sopp(12, 0),
        vop2(26, 3, int(31), 2),
        vop2(27, 4, int(2), 2),
        vop2(26, 4, int(30), 4),
        vec![vop2(28, 3, LIT, 3)[0], 1f32.to_bits()],
        vec![vop2(28, 4, LIT, 4)[0], 1f32.to_bits()],
        vop1(1, 7, int(0)),
        extra,
        vec![sop2(0, M0, LIT, int(3))[0], allocation],
        sopp(16, 9),
        sop1(4, EXEC_LO, int(1)),
        vec![vop1(1, 6, LIT)[0], 0x00200400],
        exp(20, 1, true, false, [6, 0, 0, 0]),
        sop1(4, EXEC_LO, int(7)),
        exp(12, 15, true, false, [3, 4, 7, 9]),
        exp(32, 15, false, false, [9, 7, 7, 9]),
        exp(33, 15, false, false, [7; 4]),
    ]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    Isa::Ps5.lower(&p, &o).map_err(|e| e.to_string())
}

#[test]
fn ngg_compute_repacks_second_triangle() {
    use relift_gpu_spvi::{Memory, group::run_workgroup};
    let spv = repacked(6, 4096, vec![]).expect("NGG compute launch");
    spirv_val(&spv);
    let mut env = env();
    env.uniforms.insert((0, 0), 0x10000);
    env.uniforms.insert((0, 1), 0x20000);
    env.uniforms.insert((0, 2), 0x30000);
    let mem = Memory {
        regions: vec![
            (0x10000, vec![0; 512]),
            (0x20000, vec![0; 512]),
            (0x30000, vec![255; 2048]),
        ],
    };
    let mut done = run_workgroup(
        &spv,
        &env,
        &Memory { regions: vec![] },
        mem,
        [1; 3],
        1,
        1000000,
    )
    .unwrap();
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    let mut word = |n: u64| done.mem.read(0x30000 + 4 * n, 4) as u32;
    for (i, [x, y]) in [[-1f32, -1.], [1., 1.], [-1., 1.]].into_iter().enumerate() {
        let base = 12 * i as u64;
        assert_eq!(
            [word(base), word(base + 1), word(base + 2), word(base + 3)],
            [x.to_bits(), y.to_bits(), 0, 1f32.to_bits()]
        );
    }
    assert_eq!(word(36), u32::MAX);
    assert_eq!(
        (384..388).map(&mut word).collect::<Vec<_>>(),
        [0, 1, 2, u32::MAX]
    );
    assert_eq!(
        (416..422).map(word).collect::<Vec<_>>(),
        [3, 1, 0, 0, 0, u32::MAX]
    );
    let reader = relift_gpu_amdgpu::lower::vertex_reader();
    spirv_val(&reader);
    if let Some(path) = std::env::var_os("RELIFT_NGG_FIXTURE") {
        use std::io::Write;
        let mut out = Vec::new();
        writeln!(out, "static const uint32_t ngg_repack[] = {{").unwrap();
        let words = [vec![spv.len() as u32], spv, reader].concat();
        for row in words.chunks(8) {
            for word in row {
                write!(out, " 0x{word:08x},").unwrap();
            }
            writeln!(out).unwrap();
        }
        writeln!(out, "}};").unwrap();
        relift_cache::write_if_changed(std::path::Path::new(&path), &out).unwrap();
    }
}

#[test]
fn ngg_compute_reservation_and_store_stops() {
    for (n, a, extra, why) in [
        (33, 4096, vec![], "NGG group"),
        (6, 4096 + 4, vec![], "NGG allocation"),
        (6, 4096, global(28, 0, 1, 4, 0, 0), "NGG guest store"),
    ] {
        let err = repacked(n, a, extra).unwrap_err();
        assert!(err.contains(why), "{err}");
    }
}

#[test]
fn recorded_vertex_separates_exec_and_publication() {
    use relift_gpu_amdgpu::lower::lower_ps5_recorded_vertex_batch;
    for width in [32, 64] {
        let mut o = Options::compute_wave(0, [width, 1, 1], 0, 0);
        o.stage = Stage::Vertex;
        o.wave64 = width == 64;
        let code = prog(&[
            vopc(193, int(0), 0),
            vop1(1, 4, VCC_LO),
            vop1(1, 5, if width == 64 { VCC_HI } else { int(0) }),
            vop1(1, 6, EXEC_LO),
            vop1(1, 7, if width == 64 { EXEC_HI } else { int(0) }),
            exp(12, 15, true, false, [0; 4]),
            exp(32, 15, false, false, [4, 5, 6, 7]),
            exp(33, 15, false, false, [0; 4]),
        ]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let spv = lower_ps5_recorded_vertex_batch(&p, &o).unwrap();
        spirv_val(&spv);
        let mut inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![0xdead_beef; (12 * width) as usize],
            inputs: vec![],
            outputs: vec![],
        };
        inv.abi[32] = width;
        let upper = u32::from(width == 64) << 31;
        let mut launch = vec![0b1011, upper, 0b1010, upper, 0b1000, upper];
        launch.extend((0..width).rev().map(|i| i + 100));
        let out = execute_bound(&spv, &o, &inv, [0; 3], 0, &launch);
        assert_eq!(out.abi[ABI_FAULT as usize], 0);
        for (lane, &record) in out.mem.as_chunks::<12>().0.iter().enumerate() {
            if lane == 3 || lane == 63 {
                let id = 100 + width - 1 - lane as u32;
                assert_eq!(
                    record,
                    [id, id, id, id, 0b1010, upper, 0b1010, upper, id, id, id, id]
                );
            } else {
                assert_eq!(record, [0xdead_beef; 12], "non-publishing lane {lane}");
            }
        }
        launch[4] |= 1 << 2;
        let out = execute_bound(&spv, &o, &inv, [0; 3], 0, &launch);
        assert_eq!(
            out.abi[ABI_FAULT as usize],
            relift_gpu_amdgpu::lower::fault::VERTEX_EXPORT
        );
        assert_eq!(out.mem, inv.mem);
    }
}

fn program(width: u32) -> Vec<u32> {
    let half = (width / 2) as i32;
    prog(&[
        sop1(4, 4, EXEC_LO),
        sopp(2, 1),
        vop1(1, 3, int(8)),
        vopc(193, int(7), 0),
        vop1(1, 4, VCC_LO),
        vop1(1, 5, if width == 64 { VCC_HI } else { int(0) }),
        vop3b(783, 1, 8, [int(-9), v(0), 0]),
        vop1(1, 6, 8),
        vop1(1, 7, if width == 64 { 9 } else { int(0) }),
        vop2(27, 2, int(half + 1), 0),
        vopc(209, int(half), 2),
        vop1(2, 10, v(0)),
        sop1(4, 12, EXEC_LO),
        sop1(4, EXEC_LO, 4),
        vop1(1, 8, 12),
        vop1(1, 9, if width == 64 { 13 } else { int(0) }),
        vop1(1, 10, 10),
        vop1(1, 11, 242),
        exp(12, 15, true, false, [3, 3, 3, 11]),
        exp(32, 15, false, false, [4, 5, 6, 7]),
        exp(33, 15, false, false, [8, 9, 10, 0]),
    ])
}

fn reference(width: u32, count: u32, id: u32) -> [u32; 12] {
    let start = id / width * width;
    let ids = start..count.min(start + width);
    let mask = |predicate: &dyn Fn(u32) -> bool| {
        ids.clone()
            .filter(|&i| predicate(i))
            .fold(0u64, |m, i| m | (1 << (i - start)))
    };
    let cmp = mask(&|i| i > 7);
    let carry = mask(&|i| i.checked_add(u32::MAX - 8).is_none());
    let active = |i: u32| i % width >= width / 2 && i % 2 == 1;
    let exec = mask(&active);
    let first = ids.clone().find(|&i| active(i)).unwrap_or(start);
    [
        0,
        0,
        0,
        1f32.to_bits(),
        cmp as u32,
        (cmp >> 32) as u32,
        carry as u32,
        (carry >> 32) as u32,
        exec as u32,
        (exec >> 32) as u32,
        first,
        id,
    ]
}

#[test]
fn packed_vertex_rejects_non_dense_launches_and_other_exports() {
    let words = program(32);
    let lower = |words: &[u32], threads| {
        let mut o = Options::compute_wave(0, threads, 0, 0);
        o.stage = Stage::Vertex;
        Isa::Ps5.lower(&Isa::Ps5.decode_all(words).unwrap(), &o)
    };
    for shape in [[0, 1, 1], [31, 1, 1], [32, 2, 1]] {
        assert!(lower(&words, shape).is_err());
    }
    let mut wrong = words.clone();
    let last = wrong.len() - 3;
    wrong[last] = exp(34, 15, false, false, [8, 9, 10, 0])[0];
    assert!(lower(&wrong, [32, 1, 1]).is_err());
    let store = [global(28, 0, 1, 2, 0, 0), words].concat();
    assert!(lower(&store, [32, 1, 1]).is_err());
}

#[test]
fn packed_vertex_masks_and_first_lane_survive_a_partial_wave() {
    for width in [32, 64] {
        let count = width + width / 2 + 5;
        let mut o = Options::compute_wave(0, [width, 1, 1], 0, 0);
        o.stage = Stage::Vertex;
        o.wave64 = width == 64;
        let code = Isa::Ps5.decode_all(&program(width)).unwrap();
        let spv = Isa::Ps5.lower(&code, &o).expect("packed vertex batch");
        spirv_val(&spv);
        let mut inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![0xdead_beef; (24 * width) as usize],
            inputs: vec![],
            outputs: vec![],
        };
        inv.abi[32] = count;
        for wave in 0..count.div_ceil(width) {
            let out = execute_module(&spv, &o, &inv, [wave, 0, 0], 0);
            assert_eq!(out.abi[ABI_FAULT as usize], 0);
            inv.mem = out.mem;
        }
        for (i, &record) in inv.mem.as_chunks::<12>().0.iter().enumerate() {
            let expected = if i < count as usize {
                reference(width, count, i as u32)
            } else {
                [0xdead_beef; 12]
            };
            assert_eq!(record, expected, "width={width} vertex={i}");
        }
    }
}

fn triangle(packed: bool) -> Vec<u32> {
    let mut code = vec![vop1(1, 7, 242), vop1(1, 4, 243), vop1(1, 5, 243)];
    if packed {
        code.extend([sopc(6, EXEC_LO, int(7)), sopp(4, 6)]);
    }
    code.extend([
        [vop1(1, 6, LIT), vec![3f32.to_bits()]].concat(),
        vopc(194, int(1), 0),
        vop2(1, 4, 243, 6),
        vopc(194, int(2), 0),
        vop2(1, 5, 243, 6),
        exp(12, 15, true, false, [4, 5, 3, 7]),
        exp(32, 15, false, false, [7, 3, 3, 7]),
        exp(33, 15, false, false, [3; 4]),
    ]);
    prog(&code)
}

#[test]
fn packed_triangle_observes_entry_exec() {
    for packed in [true, false] {
        let words = triangle(packed);
        let code = Isa::Ps5.decode_all(&words).unwrap();
        let mut o = Options::graphics(Stage::Vertex, 0, 0);
        o.float_mode = 0xc0;
        if packed {
            o.workgroup = Options::compute_wave(0, [32, 1, 1], 0, 0).workgroup;
        }
        let spv = Isa::Ps5.lower(&code, &o).expect("triangle");
        spirv_val(&spv);
        let mut inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![0; 36],
            inputs: vec![],
            outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4), (out_loc(1), 4)],
        };
        inv.abi[32] = if packed { 3 } else { 0 };
        if packed {
            inv.mem = execute_module(&spv, &o, &inv, [0; 3], 0).mem;
        }
        for id in 0..3 {
            inv.inputs = vec![(builtin(1, 42), vec![id]), (builtin(1, 43), vec![0])];
            let reader = relift_gpu_amdgpu::lower::vertex_reader();
            spirv_val(&reader);
            let result = execute_module(if packed { &reader } else { &spv }, &o, &inv, [0; 3], 0);
            let pos = &result.outputs[0];
            assert_eq!(result.outputs[1], [1f32.to_bits(), 0, 0, 1f32.to_bits()]);
            assert_eq!(result.outputs[2], [0; 4]);
            assert_eq!(
                *pos,
                [
                    if id == 1 { 3f32 } else { -1.0 },
                    if id == 2 { 3.0 } else { -1.0 },
                    0.,
                    1.
                ]
                .map(f32::to_bits)
            );
        }
    }
}

#[test]
fn packed_memory_and_export_buffers_are_distinct() {
    let words = prog(&[
        sopc(6, EXEC_LO, int(7)),
        sopp(4, 3),
        vop2(26, 1, int(2), 0),
        mubuf(12, 4, 1, 0, int(0), 0),
        exp(12, 15, true, false, [4; 4]),
        exp(32, 15, false, false, [4; 4]),
        exp(33, 15, false, false, [4; 4]),
    ]);
    let mut inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 36],
        inputs: vec![],
        outputs: vec![],
    };
    inv.abi[..4].copy_from_slice(&[0x1000, 0, 12, 3 << 28]);
    inv.abi[32] = 3;
    inv.abi[34] = 0x1000;
    for width in [32, 64] {
        let mut o = Options::compute_wave(4, [width, 1, 1], 0, 0);
        o.wave64 = width == 64;
        o.stage = Stage::Vertex;
        let spv = Isa::Ps5
            .lower(&Isa::Ps5.decode_all(&words).unwrap(), &o)
            .unwrap();
        spirv_val(&spv);
        let result = execute_bound(&spv, &o, &inv, [0; 3], 0, &[101, 202, 303]);
        assert_eq!(result.abi[ABI_FAULT as usize], 0);
        assert_eq!(result.mem, [[101; 12], [202; 12], [303; 12]].concat());
    }
}
