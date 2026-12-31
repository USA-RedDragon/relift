//! Vertex and pixel programs: attribute fetch with BUFFER_LOAD_FORMAT_*
//! through a V# the program loads with SMEM (ISA §8.1.5, §8.1.8 and the
//! format table, §8.2.8), position and parameter exports (§11.2.2),
//! V_INTERP_P1/P2/MOV_F32 from the LDS parameters (§10.4.2) and colour
//! exports with DONE and VM (§11.2.1). Each runs in the known-answer form
//! and, where the stage's Vulkan interface has the values, in the graphics
//! form on `relift-gpu-spvi`'s graphics I/O.

use crate::common::*;
use relift_gpu_amdgpu::lower::{
    ABI_BASE_INSTANCE, ABI_FAULT, ABI_MEMORY_BASE, ABI_USER_SGPR, ABI_WORDS, LowerError, Options,
    Stage, fault,
};
use relift_gpu_nv::spirv::norm_f32;

const ONE: u32 = 0x3f80_0000;

#[test]
fn ps5_mixed_flat_move_preserves_subnormal_bits() {
    use relift_gpu_amdgpu::lower::lower_mixed_center;
    use relift_gpu_amdgpu::{Decode, Isa};

    let words = [
        0xbefc030b, 0xc8080000, 0xc80e0402, 0xc8090001, 0xc8100800, 0xc8110801, 0xf800180f,
        0x02040302, 0xbf810000,
    ];
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 11, 2);
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    let spv = lower_mixed_center(&p, &o, 2).unwrap();
    spirv_val(&spv);
    for x in [0x80000001, 1, 0x807fffff, 0x7fc01234] {
        let inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![0; 4],
            inputs: vec![
                (builtin(1, 5286), vec![ONE, 0, 0]),
                (in_loc(0), vec![ONE; 12]),
                (in_loc(1), vec![x; 4]),
                (in_loc(2), vec![0x40000000; 12]),
            ],
            outputs: vec![(out_loc(0), 4)],
        };
        let result = execute_module(&spv, &o, &inv, [0; 3], 0);
        assert_eq!(result.outputs[0][1], x);
        assert_eq!(result.outputs[0], [ONE, x, 0x40000000, ONE]);
    }
}

#[test]
fn ps5_wave32_follows_scalar_mask_consumers() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut missed = Vec::new();
    for stage in [Stage::Vertex, Stage::Pixel] {
        let vertex = stage == Stage::Vertex;
        let o = Options::graphics(stage, 0, 0);
        let check = sopc(6, VCC_LO, int(7));
        let copy = sop1(3, 8, VCC_LO);
        for (label, path) in [
            ("mov", vec![check.clone(), sop1(3, 8, 253)]),
            ("cmov", vec![check.clone(), sop1(5, 8, 129)]),
            ("cmovk", vec![check.clone(), sopk(2, 8, 1)]),
            ("wrexec", vec![sop1(70, 8, VCC_LO)]),
            ("bitset", vec![copy.clone(), sop1(27, 8, 131)]),
            ("addk", vec![copy.clone(), sopk(15, 8, 1)]),
            ("address", vec![copy.clone(), smem(0, 8, 0, 8, 0)]),
            ("branch", vec![check, sopp(5, 1), sop1(3, 8, 129)]),
        ] {
            let mut code = vec![sop1(3, 8, 128), vopc(194, 129, 0)];
            code.extend(path);
            code.push(vop1(1, 4, 8));
            code.push(exp(if vertex { 12 } else { 0 }, 15, true, !vertex, [4; 4]));
            let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
            match Isa::Ps5.lower(&p, &o) {
                Err(LowerError::Unsupported(reason))
                    if reason.contains("observable guest wave placement") => {}
                other => missed.push((stage, label, other.err())),
            }
        }
    }
    assert!(missed.is_empty(), "{missed:?}");
}

#[test]
fn ps5_wave32_stops_only_actual_comparison_mask_observers() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    for (stage, inputs, sampler) in [
        (Stage::Vertex, 0, false),
        (Stage::Pixel, 0, false),
        (Stage::Pixel, 2, true),
    ] {
        let vertex = stage == Stage::Vertex;
        let export = exp(if vertex { 12 } else { 0 }, 15, true, !vertex, [4; 4]);
        let mut o = Options::graphics(stage, 0, inputs);
        o.combined_sampler = sampler;
        let lower = |code: &[Vec<u32>]| {
            let p = Isa::Ps5.decode_all(&prog(code)).unwrap();
            Isa::Ps5.lower(&p, &o)
        };
        let cmp = vopc(194, 129, 0);
        let implicit = [cmp.clone(), vop1(1, 4, VCC_LO), export.clone()];
        let copied = [
            cmp.clone(),
            sop1(3, 8, VCC_LO),
            vop1(1, 4, 8),
            export.clone(),
        ];
        let killed = [
            cmp.clone(),
            sop1(3, 8, VCC_LO),
            sop1(3, 8, 128),
            vop1(1, 4, 8),
            export.clone(),
        ];
        let consumed = [
            cmp.clone(),
            vop1(1, 5, 242),
            vop2(1, 4, 128, 5),
            export.clone(),
        ];
        for code in [&implicit[..], &copied[..]] {
            assert!(
                matches!(lower(code), Err(LowerError::Unsupported(reason)) if reason.contains("observable guest wave placement"))
            );
        }
        for code in [&killed[..], &consumed[..]] {
            spirv_val(&lower(code).expect("no comparison mask read as data"));
        }
    }
}

#[test]
fn ps5_projected_pixel_discard_uses_own_position_not_helper_mask() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let prefix = [
        vop1(1, 4, 242),
        vec![vopc(0x14, 255, 0)[0], 31f32.to_bits()],
    ];
    let mut o = Options::graphics(Stage::Pixel, 0, 1 << 8);
    o.wave64 = true;
    let mut code = prefix.to_vec();
    code.push(exp(0, 15, true, true, [4; 4]));
    let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let spv = Isa::Ps5.lower(&p, &o).expect("lane-local position discard");
    spirv_val(&spv);
    assert!(spv[5..].contains(&0x0001_00fc));

    let mut observed = prefix.to_vec();
    observed.extend([
        vop1(2, 10, v(0)),
        vop1(1, 4, 10),
        exp(0, 15, true, true, [4; 4]),
    ]);
    let p = Isa::Ps5.decode_all(&prog(&observed)).unwrap();
    assert!(
        matches!(Isa::Ps5.lower(&p, &o), Err(LowerError::Unsupported(reason)) if reason.contains("observable guest wave placement"))
    );
}

fn ps5_alpha_test(order: &str) -> Vec<u32> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    use relift_gpu_nv::spirv::op;

    let mut code = vec![vop1(1, 0, 240), vop1(1, 1, 240), vop1(1, 4, 242)];
    let sample = vec![0xf0800f09, 0x00400800];
    let alpha = if order == "sampled alpha" { 11 } else { 4 };
    if order == "sampled alpha" {
        code.push(sample.clone());
        code.push(sopp(12, 0x3f70));
    }
    if order == "branch" {
        code.extend([sopc(0, 0, 128), sopp(4, 1)]);
    }
    let cmp = if order == "all" { 0x10 } else { 0x11 };
    code.push(vopc(cmp, 240, alpha));
    code.push(sopp(
        8,
        if order == "sample after" {
            7
        } else if order == "depth" {
            5
        } else {
            3
        },
    ));
    if order == "sample after" {
        code.extend([sample, sopp(12, 0x3f70), sopp(0, 0)]);
    }
    if order == "depth" {
        code.push(exp(8, 1, false, false, [4; 4]));
    }
    code.extend([
        exp(
            0,
            15,
            true,
            true,
            [if order.starts_with("sample") { 8 } else { 4 }; 4],
        ),
        sopp(1, 0),
        exp(9, 0, true, true, [0; 4]),
    ]);
    let mut o = Options::graphics(Stage::Pixel, 12, 0);
    o.wave64 = true;
    o.combined_sampler = order.starts_with("sample");
    let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    assert!(p.iter().any(|i| i.name().starts_with("V_CMPX_")));
    let spv = Isa::Ps5.lower(&p, &o).expect("translate pixel alpha test");
    spirv_val(&spv);
    assert!(spv[5..].contains(&(0x0001_0000 | u32::from(op::KILL))));
    spv
}

fn ps5_discard_sample_with_scalar_write(
    write: Vec<u32>,
    before_sample: bool,
    wave64: bool,
) -> Result<Vec<u32>, LowerError> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut code = vec![vop1(1, 0, 240), vop1(1, 1, 240), vop1(1, 4, 242)];
    let sample = vec![0xf0800f09, 0x00400800];
    let wait = sopp(12, 0x3f70);
    code.extend(if before_sample {
        [write, sample, wait]
    } else {
        [sample, wait, write]
    });
    code.extend([
        vopc(0x11, 240, 4),
        sopp(8, 3),
        exp(0, 15, true, true, [8, 9, 10, 11]),
        sopp(1, 0),
        exp(9, 0, true, true, [0; 4]),
    ]);
    let program = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let mut options = Options::graphics(Stage::Pixel, 12, 0);
    options.wave64 = wave64;
    options.combined_sampler = true;
    Isa::Ps5.lower(&program, &options)
}

#[test]
fn ps5_discard_sample_refuses_scalar_overwrites_before_descriptor_use() {
    for wave64 in [true, false] {
        for write in [
            vop3(2, 4, [v(0), v(1), 0]),
            vop3b(783, 5, 4, [v(0), v(1), 0]),
            sop1(4, 10, 128),
            vop1(2, 4, v(0)),
            vop3(0x360, 4, [v(0), 128, 0]),
        ] {
            let err = ps5_discard_sample_with_scalar_write(write, true, wave64)
                .expect_err("lowered a sample with an overwritten image or sampler word");
            assert!(err.to_string().contains("descriptor overwritten"), "{err}");
        }
    }
    for write in [vop3(2, 4, [v(0), v(1), 0]), sop1(4, 10, 128)] {
        let spv = ps5_discard_sample_with_scalar_write(write, false, true)
            .expect("scalar descriptor words are dead after the last image use");
        spirv_val(&spv);
    }
}

#[test]
fn ps5_pixel_discards_with_alpha_from_a_texture() {
    ps5_alpha_test("sampled alpha");
}

#[test]
fn ps5_pixel_queries_lod_after_discard_with_quad_coordinates() {
    use relift_gpu_nv::spirv::op;

    let spv = ps5_discard_query_lod([0xf180_0308, 0x0040_0800], &[], &[], 0x3f70)
        .expect("translate IMAGE_GET_LOD on quad-defined coordinates after discard");
    spirv_val(&spv);
    let mut merges = Vec::new();
    let mut queried = false;
    let mut killed = false;
    let mut words = &spv[5..];
    while let Some(&inst) = words.first() {
        match inst as u16 {
            op::SELECTION_MERGE => merges.push(words[1]),
            op::LABEL if merges.last() == Some(&words[1]) => {
                merges.pop();
            }
            op::IMAGE_QUERY_LOD => {
                assert!(
                    !killed && merges.is_empty(),
                    "query must include neighboring lanes"
                );
                queried = true;
            }
            op::KILL => killed = true,
            _ => {}
        }
        words = &words[(inst >> 16) as usize..];
    }
    assert!(queried && killed, "missing LOD query or final discard");
}

fn ps5_discard_query_lod(
    query: [u32; 2],
    prefix: &[Vec<u32>],
    masked: &[Vec<u32>],
    wait: i16,
) -> Result<Vec<u32>, LowerError> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut code = vec![vop1(1, 0, 240), vop1(1, 1, 240), vop1(1, 4, 242)];
    code.extend_from_slice(prefix);
    code.extend([
        vopc(0x11, 240, 4),
        sopp(
            8,
            6 + i16::try_from(masked.iter().map(Vec::len).sum::<usize>()).unwrap(),
        ),
    ]);
    code.extend_from_slice(masked);
    code.extend([
        query.to_vec(),
        sopp(12, wait),
        exp(0, 15, true, true, [8, 9, 8, 9]),
        sopp(1, 0),
        exp(9, 0, true, true, [0; 4]),
    ]);
    let program = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    assert!(program.iter().any(|i| i.name() == "IMAGE_GET_LOD"));
    let mut options = Options::graphics(Stage::Pixel, 12, 0);
    options.wave64 = true;
    options.combined_sampler = true;
    Isa::Ps5.lower(&program, &options)
}

#[test]
fn ps5_pixel_query_lod_refuses_unproved_operands() {
    let query = [0xf180_0308, 0x0040_0800];
    for (words, reason) in [
        ([query[0] | 16, query[1]], "controls"),
        ([query[0], query[1] | 1 << 30], "controls"),
        ([query[0] | 1 << 10, query[1]], "controls"),
        ([query[0], query[1] | 1], "uninitialized coordinates"),
        ([query[0], query[1] | 1 << 16], "direct descriptor"),
    ] {
        let err = ps5_discard_query_lod(words, &[], &[], 0x3f70).unwrap_err();
        assert!(err.to_string().contains(reason), "{err}");
    }
    let err = ps5_discard_query_lod(query, &[], &[], 0x3f71).unwrap_err();
    assert!(err.to_string().contains("IMAGE_GET_LOD wait"), "{err}");
    let err = ps5_discard_query_lod(query, &[sop1(3, 8, 128)], &[], 0x3f70).unwrap_err();
    assert!(err.to_string().contains("descriptor overwritten"), "{err}");
    let err = ps5_discard_query_lod(query, &[], &[vop1(1, 0, 242)], 0x3f70).unwrap_err();
    assert!(err.to_string().contains("masked coordinate write"), "{err}");
}

#[test]
fn ps5_pixel_discards_before_sampling() {
    ps5_alpha_test("sample after");
}

#[test]
fn ps5_pixel_discards_inside_a_uniform_branch() {
    ps5_alpha_test("branch");
}

#[test]
fn ps5_pixel_discards_all_lanes_with_execz() {
    ps5_alpha_test("all");
}

fn ps5_discard_sample_lz(
    sample: &[u32],
    coord: Vec<u32>,
    wait: Vec<u32>,
    prefix: &[Vec<u32>],
) -> Result<Vec<u32>, LowerError> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let tail = [
        coord,
        sample.to_vec(),
        wait,
        exp(0, 15, true, true, [8, 9, 10, 11]),
        sopp(1, 0),
    ];
    let skip = tail.iter().map(Vec::len).sum::<usize>();
    let mut code = prefix.to_vec();
    code.extend([
        vop1(1, 4, 242),
        vopc(0x11, 240, 4),
        sopp(8, i16::try_from(skip).unwrap()),
    ]);
    code.extend(tail);
    code.push(exp(9, 0, true, true, [0; 4]));
    let program = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let mut options = Options::graphics(Stage::Pixel, 12, 0);
    options.wave64 = true;
    options.combined_sampler = true;
    Isa::Ps5.lower(&program, &options)
}

#[test]
fn ps5_discard_sample_lz_needs_only_live_coordinates() {
    use relift_gpu_nv::spirv::op;

    let spv = ps5_discard_sample_lz(
        &[0xf09c0f08, 0x00400800],
        vop1(1, 0, 240),
        sopp(12, 0x3f70),
        &[vop1(1, 1, 240)],
    )
    .expect("level-zero sampling with a coordinate written only in surviving lanes");
    spirv_val(&spv);
    assert!(spv[5..].contains(&(0x0007_0000 | u32::from(op::IMAGE_SAMPLE_EXPLICIT_LOD))));
    assert!(!spv[5..].contains(&(0x0005_0000 | u32::from(op::IMAGE_SAMPLE_IMPLICIT_LOD))));
    assert!(spv[5..].contains(&(0x0001_0000 | u32::from(op::KILL))));
}

fn ps5_discard_gradient(sample: &[u32], skip_reg: Option<u8>) -> Result<Vec<u32>, LowerError> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut body = vec![vop1(1, 16, 242), vopc(0x11, 240, 16), sopp(8, 0)];
    let branch = body.len() - 1;
    for reg in 0..=6 {
        if skip_reg != Some(reg) {
            body.push(vop1(1, u32::from(reg), 240));
        }
    }
    body.extend([
        sample.to_vec(),
        sopp(12, 0x3f70),
        exp(0, 15, true, true, [8, 9, 10, 11]),
        sopp(1, 0),
    ]);
    let skip = body[branch + 1..].iter().map(Vec::len).sum::<usize>();
    body[branch] = sopp(8, i16::try_from(skip).unwrap());
    body.push(exp(9, 0, true, true, [0; 4]));
    let program = Isa::Ps5.decode_all(&prog(&body)).unwrap();
    let mut options = Options::graphics(Stage::Pixel, 12, 0);
    options.wave64 = true;
    options.combined_sampler = true;
    Isa::Ps5.lower(&program, &options)
}

#[test]
fn ps5_discard_sample_bias_requires_whole_quads() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard};
    let lower = |sample: &[u32], wqm: bool| {
        let mut words = vec![0xbe8c047e];
        if wqm {
            words.push(0xbefe0a7e);
        }
        words.extend([0x7e0402f3, 0x100600ff, 0x3f000000, 0x7e0802f0]);
        words.extend_from_slice(sample);
        words.extend([
            0xbf8c3f70, 0xbefe040c, 0x7c2200ff, 0x40e00000, 0xbf880003, 0xf800180f, 0x0b0a0908,
            0xbf810000, 0xf8001890, 0, 0xbf810000,
        ]);
        let program = Isa::Ps5.decode_all(&words).unwrap();
        let mut options = Options::graphics(Stage::Pixel, 12, 0x100);
        options.wave64 = true;
        options.combined_sampler = true;
        options.color_format = 9;
        options.float_mode = 0xc0;
        options.ieee = false;
        options.dx10_clamp = Some(false);
        lower_pixel_discard(&program, &options)
    };
    for sample in [
        vec![0xf0940f08, 0x00400802],
        vec![0xf0940f0a, 0x00400802, 0x0403],
        vec![0xf0940f0b, 0x00400802, 0x0403],
    ] {
        let module = lower(&sample, true).expect("lower discard IMAGE_SAMPLE_B");
        spirv_val(&module);
        let mut words = &module[5..];
        let mut merges = Vec::new();
        let mut seen = false;
        while let Some(&header) = words.first() {
            let (i, tail) = words.split_at((header >> 16) as usize);
            match header as u16 {
                247 => merges.push(i[1]),
                248 if merges.last() == Some(&i[1]) => {
                    merges.pop();
                }
                87 => {
                    assert!(!seen && merges.is_empty());
                    assert_eq!(i[5], 1);
                    seen = true;
                }
                252 => assert!(seen),
                _ => (),
            }
            words = tail;
        }
        assert!(seen);
        assert!(lower(&sample, false).is_err());
    }
    assert!(lower(&[0xf0940f0a, 0x00400802, 0x0503], true).is_err());
    assert!(lower(&[0xf0940f08, 0x40400802], true).is_err());
}

#[test]
fn ps5_discard_sample_l_preserves_explicit_level() {
    for sample in [
        vec![0xf0900f08, 0x00400800],
        vec![0xf0900f0a, 0x00400801, 0x0403],
    ] {
        let module = ps5_discard_gradient(&sample, None).expect("lower discard IMAGE_SAMPLE_L");
        spirv_val(&module);
        let mut words = &module[5..];
        let mut hits = 0;
        while let Some(&header) = words.first() {
            let (i, tail) = words.split_at((header >> 16) as usize);
            if header as u16 == 88 {
                assert_eq!(i.len(), 7);
                assert_eq!(i[5], 2);
                hits += 1;
            }
            words = tail;
        }
        assert_eq!(hits, 1);
    }
    for reg in 0..3 {
        assert!(ps5_discard_gradient(&[0xf0900f08, 0x00400800], Some(reg)).is_err());
    }
    for sample in [
        vec![0xf0900f08, 0x004008fe],
        vec![0xf0900f08, 0x40400800],
        vec![0xf0900f0a, 0x00400800, 0x010403],
        vec![0xf0900f08, 0x0040fe00],
        vec![0xf0900f08, 0x00600800],
    ] {
        assert!(ps5_discard_gradient(&sample, None).is_err());
    }
}

#[test]
fn ps5_discard_sample_d_uses_explicit_gradients_on_surviving_lanes() {
    use relift_gpu_nv::spirv::op;

    for sample in [
        vec![0xf0880f08, 0x00400800],
        vec![0xf0880f28, 0x00400800],
        vec![0xf0880f0c, 0x00400800, 0x04030201, 5],
        vec![0xf0880f2c, 0x00400800, 0x05010304, 0x0206],
    ] {
        let spv = ps5_discard_gradient(&sample, None).expect("lower discard IMAGE_SAMPLE_D");
        spirv_val(&spv);
        let mut hits = 0;
        let mut words = &spv[5..];
        while let Some(&header) = words.first() {
            let len = (header >> 16) as usize;
            let (i, tail) = words.split_at(len);
            if header as u16 == op::IMAGE_SAMPLE_EXPLICIT_LOD {
                assert_eq!(i.len(), 8);
                assert_eq!(i[5], 4);
                hits += 1;
            }
            words = tail;
        }
        assert_eq!(hits, 1);
    }
}

#[test]
fn ps5_discard_sample_d_refuses_bad_operands() {
    for reg in 0..=6 {
        let err = ps5_discard_gradient(&[0xf0880f28, 0x00400800], Some(reg)).unwrap_err();
        assert!(
            err.to_string()
                .contains("uninitialized gradient or coordinate")
        );
    }
    for sample in [
        vec![0xf0880f08, 0x004008fb],
        vec![0xf0880f08, 0x0040fe00],
        vec![0xf0880f08, 0x40400800],
        vec![0xf0880f08, 0x80400800],
        vec![0xf0880f08, 0x00600800],
        vec![0xf0880f10, 0x00400800],
        vec![0xf0880f0a, 0x00400800, 0x04030201],
        vec![0xf0880f2c, 0x00400800, 0x04030201, 0xff05],
    ] {
        assert!(ps5_discard_gradient(&sample, None).is_err());
    }
}

#[test]
fn ps5_discard_sample_lz_compact_array_uses_three_coordinates() {
    for mask in [1, 7, 15] {
        let spv = ps5_discard_sample_lz(
            &[0xf09c0028 | mask << 8, 0x00400800],
            vop1(1, 0, 240),
            sopp(12, 0x3f70),
            &[
                vop1(1, 1, 241),
                vop1(1, 2, 242),
                vop1(1, 9, 128),
                vop1(1, 10, 128),
                vop1(1, 11, 242),
            ],
        )
        .expect("level-zero sampling from a compact 2D array");
        spirv_val(&spv);
        let mut words = &spv[5..];
        let (mut array, mut lod) = (None, None);
        while !words.is_empty() {
            let (i, rest) = words.split_at((words[0] >> 16) as usize);
            match i[0] as u16 {
                25 if i[3] == 1 && i[5] == 1 => array = Some(i[1]),
                88 if i[5] == 2 => lod = Some(i[6]),
                _ => {}
            }
            words = rest;
        }
        assert!(array.is_some());
        let lod = lod.expect("explicit LOD operand");
        assert!(
            spv.windows(4)
                .any(|i| i[0] == 0x0004_002b && i[2..] == [lod, 0])
        );
        assert!(spv[5..].contains(&0x0001_00fc));
    }
}

#[test]
fn ps5_discard_sample_lz_reads_nonconsecutive_2d_coordinates() {
    use relift_gpu_nv::spirv::op;

    for mask in [1, 7] {
        let spv = ps5_discard_sample_lz(
            &[0xf09c000a | mask << 8, 0x004008ff, 7],
            vop1(1, 255, 240),
            sopp(12, 0x3f70),
            &[
                vop1(1, 7, 241),
                vop1(1, 9, 128),
                vop1(1, 10, 128),
                vop1(1, 11, 242),
            ],
        )
        .expect("2D level-zero sample reads Y from VADDRA, not VADDR + 1");
        spirv_val(&spv);
        assert!(spv[5..].contains(&(0x0007_0000 | u32::from(op::IMAGE_SAMPLE_EXPLICIT_LOD))));
        assert!(spv[5..].contains(&(0x0001_0000 | u32::from(op::KILL))));
    }
}

#[test]
fn ps5_discard_sample_lz_refuses_unproved_nonconsecutive_2d_operands() {
    let word = 0xf09c070a;
    let descriptor = 0x00400800;
    let prefix = [vop1(1, 1, 241), vop1(1, 7, 242)];
    for (words, source, wait, reason) in [
        (
            [word, descriptor, 7],
            &prefix[..1],
            0x3f70,
            "uninitialized VGPR coordinates",
        ),
        ([word, descriptor, 7], &prefix[..], 0, "coordinates or wait"),
        (
            [word, descriptor | 1 << 16, 7],
            &prefix[..],
            0x3f70,
            "direct sampler",
        ),
        (
            [word | 1 << 12, descriptor, 7],
            &prefix[..],
            0x3f70,
            "level-zero sample operands",
        ),
        (
            [word, descriptor | 1 << 30, 7],
            &prefix[..],
            0x3f70,
            "level-zero sample operands",
        ),
        (
            [word & !0xf00, descriptor, 7],
            &prefix[..],
            0x3f70,
            "level-zero sample operands",
        ),
        (
            [word ^ 0x18, descriptor, 7],
            &prefix[..],
            0x3f70,
            "level-zero sample operands",
        ),
    ] {
        let err =
            ps5_discard_sample_lz(&words, vop1(1, 0, 240), sopp(12, wait), source).unwrap_err();
        assert!(err.to_string().contains(reason), "{words:x?}: {err}");
    }
}

#[test]
fn ps5_discard_sample_lz_nonconsecutive_array_reads_layer() {
    let sample = [0xf09c072a, 0x004008ff, 0x0703];
    let prefix = [vop1(1, 3, 241), vop1(1, 11, 242), vop1(1, 7, 242)];
    let lower = |prefix: &[Vec<u32>]| {
        ps5_discard_sample_lz(&sample, vop1(1, 255, 240), sopp(12, 0x3f70), prefix)
    };
    let spv = lower(&prefix).expect("level-zero sample with independent Y and layer");
    spirv_val(&spv);
    assert!(
        spv.windows(6)
            .any(|w| w[0] == 0x0009_0019 && w[3..] == [1, 0, 1])
    );
    let err = lower(&prefix[..2]).unwrap_err();
    assert!(err.to_string().contains("uninitialized VGPR coordinates"));
}

#[test]
fn ps5_discard_sample_lz_refuses_unproved_array_operands() {
    let valid = [0xf09c0128, 0x00400800];
    let coordinates = [vop1(1, 1, 241), vop1(1, 2, 242)];
    for (sample, prefix, reason) in [
        (
            &valid[..],
            &coordinates[..1],
            "uninitialized VGPR coordinates",
        ),
        (
            &[valid[0], valid[1] | 254],
            &coordinates[..],
            "coordinates or wait",
        ),
        (
            &[valid[0], valid[1] | 1 << 16],
            &coordinates[..],
            "direct sampler",
        ),
        (
            &[valid[0] | 2, valid[1], 0x00000701],
            &coordinates[..],
            "uninitialized VGPR coordinates",
        ),
        (
            &[valid[0] | 1 << 12, valid[1]],
            &coordinates[..],
            "level-zero sample operands",
        ),
        (
            &[valid[0] & !0xf00, valid[1]],
            &coordinates[..],
            "level-zero sample operands",
        ),
    ] {
        let err =
            ps5_discard_sample_lz(sample, vop1(1, 0, 240), sopp(12, 0x3f70), prefix).unwrap_err();
        assert!(err.to_string().contains(reason), "{sample:x?}: {err}");
    }
}

#[test]
fn ps5_discard_sample_lz_refuses_mixed_array_and_2d_binding() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = [
        0x7e000280, 0x7e020280, 0x7e0402f2, 0x7e0802f2, 0x7c2208f0, 0xbf880009, 0xf09c0f28,
        0x00400800, 0xbf8c3f70, 0xf09c0f08, 0x00400800, 0xbf8c3f70, 0xf800180f, 0x0b0a0908,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 12, 0);
    o.wave64 = true;
    o.combined_sampler = true;
    let err = Isa::Ps5.lower(&program, &o).unwrap_err();
    assert!(
        err.to_string()
            .contains("mixed 2D and 2D-array sample linkage")
    );
}

#[test]
fn ps5_discard_sample_lz_refuses_mixed_volume_and_2d_binding() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = [
        0x7e000280, 0x7e020280, 0x7e0402f2, 0x7e0802f2, 0x7c2208f0, 0xbf880009, 0xf09c0f10,
        0x00400800, 0xbf8c3f70, 0xf09c0f08, 0x00400800, 0xbf8c3f70, 0xf800180f, 0x0b0a0908,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 12, 0);
    o.wave64 = true;
    o.combined_sampler = true;
    let err = Isa::Ps5.lower(&program, &o).unwrap_err();
    assert!(err.to_string().contains("mixed 2D and 3D sample linkage"));
}

#[test]
fn ps5_discard_snapshot_compare_uses_separate_bindings() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard_snapshot};
    let words = [
        0xf40c0200, 0xfa000000, 0xf40c0400, 0xfa000020, 0xf4080600, 0xfa000040, 0xbf8cc07f,
        0x7e000280, 0x7e020281, 0xf0000908, 0x00020800, 0xbf8c3f70, 0x7e0602ff, 0x3f000000,
        0x7e0802ff, 0x3e800000, 0x7e0a02ff, 0x3e800000, 0xf0bc0108, 0x00c40603, 0xbf8c3f70,
        0x7c2212f0, 0xbf880003, 0xf800180f, 0x09060608, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let mut o = Options::graphics(Stage::Pixel, 2, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.color_format = 9;
    o.combined_sampler = true;
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let spv = lower_pixel_discard_snapshot(&program, &o).expect("discard depth snapshot SPIR-V");
    spirv_val(&spv);
    for binding in [3, 4] {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [33, binding])
        );
    }
    o.combined_sampler = false;
    assert!(lower_pixel_discard_snapshot(&program, &o).is_err());
}

#[test]
fn ps5_discard_compare_sample_uses_explicit_depth_reference() {
    let spv = ps5_discard_sample_lz(
        &[0xf0bc0108, 0x00400800],
        vop1(1, 0, 240),
        sopp(12, 0x3f70),
        &[
            vop1(1, 1, 240),
            vop1(1, 2, 242),
            vop1(1, 9, 128),
            vop1(1, 10, 128),
            vop1(1, 11, 242),
        ],
    )
    .expect("level-zero depth comparison in surviving lanes");
    spirv_val(&spv);
    let mut ops = spv[5..].iter();
    let mut cmp = 0;
    let mut kill = 0;
    while let Some(&op) = ops.next() {
        let width = (op >> 16) as usize;
        if op & 0xffff == 90 {
            assert_eq!(width, 8);
            cmp += 1;
        }
        if op & 0xffff == 252 {
            kill += 1;
        }
        ops.by_ref().take(width - 1).for_each(drop);
    }
    assert_eq!((cmp, kill), (1, 1));
}

#[test]
fn ps5_discard_refuses_mixed_load_and_level_zero_sample_linkage() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = [
        0x7e000280, 0x7e020280, 0x7e0802f2, 0x7c2208f0, 0xbf880009, 0xf0000f08, 0x00000c00,
        0xbf8c3f70, 0xf09c0f08, 0x00400800, 0xbf8c3f70, 0xf800180f, 0x0b0a0908, 0xbf810000,
        0xf8001890, 0, 0xbf810000,
    ];
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let mut options = Options::graphics(Stage::Pixel, 12, 0);
    options.wave64 = true;
    for combined_sampler in [false, true] {
        options.combined_sampler = combined_sampler;
        let err = Isa::Ps5.lower(&program, &options).unwrap_err();
        assert!(
            err.to_string()
                .contains("mixed IMAGE_LOAD and IMAGE_SAMPLE_LZ linkage"),
            "{err}"
        );
    }
}

#[test]
fn ps5_discard_sample_lz_compact_volume_reads_z() {
    let sample = [0xf09c0710, 0x00400800];
    let prefix = [vop1(1, 1, 241), vop1(1, 11, 242), vop1(1, 2, 242)];
    let lower = |prefix: &[Vec<u32>]| {
        ps5_discard_sample_lz(&sample, vop1(1, 0, 240), sopp(12, 0x3f70), prefix)
    };
    let spv = lower(&prefix).expect("compact XYZ level-zero sample");
    spirv_val(&spv);
    assert!(
        spv.windows(6)
            .any(|w| w[0] == 0x0009_0019 && w[3..] == [2, 0, 0])
    );
    let err = lower(&prefix[..2]).unwrap_err();
    assert!(err.to_string().contains("uninitialized VGPR coordinates"));
}

#[test]
fn ps5_discard_sample_lz_refuses_unproved_operands_and_wait() {
    let cases = [
        (
            [0xf09c0f08, 0x00400800],
            false,
            true,
            false,
            "uninitialized VGPR coordinates",
        ),
        (
            [0xf09c0f08, 0x00400800],
            true,
            false,
            false,
            "direct sampler, coordinates or wait",
        ),
        (
            [0xf09c0f08, 0x00400800],
            true,
            true,
            true,
            "descriptor overwritten",
        ),
        (
            [0xf09c0f10, 0x00400800],
            true,
            true,
            false,
            "uninitialized VGPR coordinates",
        ),
        (
            [0xf09c0f08, 0x40400800],
            true,
            true,
            false,
            "level-zero sample operands",
        ),
        (
            [0xf09c0f08, 0x80400800],
            true,
            true,
            false,
            "level-zero sample operands",
        ),
        (
            [0xf09d0f08, 0x00400800],
            true,
            true,
            false,
            "level-zero sample operands",
        ),
    ];
    for (sample, defined, waited, overwritten, reason) in cases {
        let mut prefix = vec![vop1(1, 1, 240)];
        if overwritten {
            prefix.push(sop1(3, 8, 128));
        }
        let coord = if defined { vop1(1, 0, 240) } else { sopp(0, 0) };
        let wait = if waited { sopp(12, 0x3f70) } else { sopp(0, 0) };
        let err = ps5_discard_sample_lz(&sample, coord, wait, &prefix).unwrap_err();
        assert!(err.to_string().contains(reason), "{sample:x?}: {err}");
    }
}

#[test]
fn ps5_pixel_discards_with_depth_export() {
    ps5_alpha_test("depth");
}

#[test]
fn ps5_pixel_discards_with_saved_coverage_and_resumes_quad_sampling() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = [
        sop1(4, 16, EXEC_LO),
        sop1(10, EXEC_LO, EXEC_LO),
        vop1(1, 4, 242),
        vop1(1, 1, 240),
        vopc(4, 240, 4),
        sop2(21, 18, 16, VCC_LO),
        sopp(4, 9),
        sop1(10, EXEC_LO, 18),
        vop1(1, 0, 240),
        vec![0xf0800f09, 0x00400800],
        sopp(12, 0x3f70),
        sop1(4, EXEC_LO, 18),
        exp(0, 15, true, true, [8, 9, 10, 11]),
        sopp(1, 0),
        exp(9, 0, true, true, [0; 4]),
    ];
    let mut options = Options::graphics(Stage::Pixel, 12, 0);
    options.wave64 = true;
    options.combined_sampler = true;
    let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    assert_eq!(p[5].name(), "S_ANDN2_B64");
    let spv = Isa::Ps5
        .lower(&p, &options)
        .expect("translate saved-live alpha test");
    spirv_val(&spv);
    assert!(spv[5..].contains(&0x0001_00fc));
}

#[test]
fn ps5_pixel_discards_before_mrt_exports_with_vm_on_the_first_target() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = [
        sop1(4, 16, EXEC_LO),
        sop1(10, EXEC_LO, EXEC_LO),
        vop1(1, 4, 242),
        vopc(4, 240, 4),
        sop2(21, 18, 16, VCC_LO),
        sopp(4, 6),
        sop1(4, EXEC_LO, 18),
        exp(0, 15, false, true, [4; 4]),
        exp(1, 15, true, false, [4; 4]),
        sopp(1, 0),
        sop1(4, EXEC_LO, 128),
        exp(0, 0, true, true, [0; 4]),
    ];
    let mut options = Options::graphics(Stage::Pixel, 0, 0);
    options.wave64 = true;
    options.color_format = 0x99;
    let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let spv = Isa::Ps5
        .lower(&p, &options)
        .expect("shared coverage for MRT0 and MRT1");
    spirv_val(&spv);
    assert!(spv[5..].contains(&0x0001_00fc));
    for loc in [0, 1] {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x0004_0047 && w[2..] == [30, loc])
        );
    }
}

#[test]
fn ps5_discard_snapshot_interleaves_flat_and_smooth_inputs() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard_snapshot};
    let mut words = vec![
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8240400, 0xc8220002, 0xc8250401,
        0xd5480006, 0x02051105, 0x7e0e0204, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf800180f,
        0x07060708, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let mut o = Options::graphics(Stage::Pixel, 2, 0x2b02);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.color_format = 9;
    let lower =
        |code: &[u32]| lower_pixel_discard_snapshot(&Isa::Ps5.decode_all(code).unwrap(), &o);
    let mixed = lower(&words).expect("discard mixed P0 SPIR-V");
    spirv_val(&mixed);
    assert!(mixed.windows(3).any(|w| w[0] == 0x30047 && w[2] == 14));
    words[5] = 0xc8260002;
    assert!(lower(&words).is_err());
    words.splice(4..7, [0xc8220002]);
    spirv_val(&lower(&words).unwrap());
}

#[test]
fn ps5_discard_snapshot_center_inputs() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard_snapshot};

    let words = [
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0xd5480006,
        0x02051105, 0x7e0e0204, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf800180f, 0x07060708,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let lower = |code: &[u32], addr| {
        let mut o = Options::graphics(Stage::Pixel, 2, addr);
        o.wave64 = true;
        o.float_mode = 0xc0;
        o.ieee = false;
        o.color_format = 9;
        lower_pixel_discard_snapshot(&Isa::Ps5.decode_all(code).unwrap(), &o)
    };
    for addr in [0x2302u32, 0x2702, 0x2b02, 0x3f02] {
        let mut code = words;
        code[7] = 0x02051100 | addr.count_ones();
        let spv = lower(&code, addr).expect("snapshot perspective sample index");
        spirv_val(&spv);
        assert!(spv[5..].contains(&0x0001_00fc));
    }
    let mut dead = words.to_vec();
    dead.splice(4..6, [0x7e1002f2]);
    spirv_val(&lower(&dead, 0x2b02).unwrap());
    dead[4] = 0x7e100300;
    assert!(lower(&dead, 0x2b02).is_err());
    for (index, bit) in [(0, 0), (4, 0), (5, 8), (7, 9), (7, 0), (13, 0)] {
        let mut bad = words;
        bad[index] ^= 1 << bit;
        assert!(lower(&bad, 0x2b02).is_err(), "word {index}, bit {bit}");
    }
}

#[test]
fn ps5_discard_snapshot_sdwa_add_modes() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard_snapshot};

    let words = [
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0x060e04f9,
        0x06862604, 0x7e1202ff, 0x38003400, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf8001c0f,
        0xffff0907, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 2, 0x2b02);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.color_format = 4;
    o.dx10_clamp = None;
    let err = lower_pixel_discard_snapshot(&p, &o).unwrap_err();
    assert!(err.to_string().contains("CLAMP/OMOD"), "{err}");
    for clamp in [false, true] {
        o.dx10_clamp = Some(clamp);
        spirv_val(&lower_pixel_discard_snapshot(&p, &o).unwrap());
    }
    o.ieee = true;
    assert!(lower_pixel_discard_snapshot(&p, &o).is_err());
    o.ieee = false;
    o.float_mode = 0xf0;
    assert!(lower_pixel_discard_snapshot(&p, &o).is_err());
}

#[test]
fn ps5_discard_snapshot_single_color() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard_snapshot};

    let mut words = [
        0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0x7e0e0204,
        0x7e1202ff, 0x38003400, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf8001c0f, 0xffff0907,
        0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let lower = |code: &[u32], format| {
        let mut o = Options::graphics(Stage::Pixel, 2, 0x2b02);
        o.wave64 = true;
        o.float_mode = 0xc0;
        o.ieee = false;
        o.color_format = format;
        lower_pixel_discard_snapshot(&Isa::Ps5.decode_all(code).unwrap(), &o)
    };
    let mut join = words.to_vec();
    join.splice(9..9, [0x876a8104, 0xbf840001, 0x816b8204, 0x996a6a6b]);
    let why = lower(&join, 4).unwrap_err().to_string();
    assert!(why.contains("observable wave mask"), "{why}");
    join.insert(9, 0x816b8104);
    spirv_val(&lower(&join, 4).expect("both paths define VCC high"));
    let spv = lower(&words, 4).expect("packed discard snapshot");
    spirv_val(&spv);
    assert!(spv[5..].contains(&0x0001_00fc));
    for (index, bit) in [(12, 0), (12, 4), (12, 10), (12, 11), (12, 12), (13, 15)] {
        let mut bad = words;
        bad[index] ^= 1 << bit;
        assert!(lower(&bad, 4).is_err(), "word {index}, bit {bit}");
    }
    assert!(lower(&words, 9).is_err());
    words[12] = 0xf8001c03;
    words[13] = 0xffffff07;
    spirv_val(&lower(&words, 4).expect("one packed pair"));
    words[12] = 0xf8001c0f;
    assert!(lower(&words, 4).is_err());
    words[12] = 0xf8001801;
    spirv_val(&lower(&words, 1).unwrap());
    assert!(lower(&words, 4).is_err());
}

#[test]
fn ps5_discard_snapshot_validates_mrt_masks_and_targets() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_pixel_discard_snapshot};

    let words = [
        0xf4000100, 0xfa000000, 0xbf8cc07f, 0x7e080204, 0x7e0002ff, 0x38003c00, 0x7e0202ff,
        0x3c003400, 0x7e0402ff, 0x3e800000, 0x7c2208f0, 0xbf880005, 0xf800140f, 0x0100, 0xf8000811,
        2, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ];
    let mut o = Options::graphics(Stage::Pixel, 2, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.color_format = 0x14;
    let lower =
        |code: &[u32]| lower_pixel_discard_snapshot(&Isa::Ps5.decode_all(code).unwrap(), &o);
    let spv = lower(&words).expect("snapshot MRT export set");
    spirv_val(&spv);
    assert!(spv[5..].contains(&0x0001_00fc));
    for (index, bit) in [(12, 12), (12, 11), (14, 4), (14, 11), (14, 12), (14, 1)] {
        let mut bad = words;
        bad[index] ^= 1 << bit;
        assert!(lower(&bad).is_err(), "word {index}, bit {bit}");
    }
}

#[test]
fn ps5_pixel_discard_rejects_uninitialized_compare_operand() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = [
        vop1(1, 4, 242),
        vopc(0x11, 240, 5),
        sopp(8, 3),
        exp(0, 15, true, true, [4; 4]),
        sopp(1, 0),
        exp(9, 0, true, true, [0; 4]),
    ];
    let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let mut options = Options::graphics(Stage::Pixel, 0, 0);
    options.wave64 = true;
    let err = Isa::Ps5.lower(&p, &options).unwrap_err();
    assert!(err.to_string().contains("uninitialized VGPR"), "{err}");
}

fn ps5_discard_load(
    first: u32,
    addr: u32,
    coordinate: bool,
    wait: bool,
    overwrite: bool,
) -> Result<Vec<u32>, relift_gpu_amdgpu::lower::LowerError> {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut code = vec![vop1(1, 0, 128)];
    if coordinate {
        code.push(vop1(1, 1, 129));
    }
    if overwrite {
        code.push(sop1(3, 7, 128));
    }
    let mut image = vec![first, 0x0000_0800 | addr];
    if first & 2 != 0 {
        image.push(5);
        if coordinate {
            code.push(vop1(1, 5, 131));
        }
    }
    code.push(image);
    if wait {
        code.push(sopp(12, 0x3f70));
    }
    code.extend([
        vopc(0x11, 240, 9),
        sopp(8, 3),
        exp(0, 15, true, true, [8, 9, 8, 9]),
        sopp(1, 0),
        exp(9, 0, true, true, [0; 4]),
    ]);
    let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let load = p.iter().find(|i| i.name() == "IMAGE_LOAD").unwrap();
    assert_eq!(load.field("DMASK"), Some(9));
    let mut options = Options::graphics(Stage::Pixel, 8, 0);
    options.wave64 = true;
    Isa::Ps5.lower(&p, &options)
}

#[test]
fn ps5_discard_load_fetches_masked_channels() {
    check_discard_load_module(0xf000_0908);
}

#[test]
fn ps5_discard_load_accepts_nonsequential_coordinates() {
    check_discard_load_module(0xf000_090a);
}

fn check_discard_load_module(first: u32) {
    let spv = ps5_discard_load(first, 0, true, true, false).expect("lower 2D IMAGE_LOAD");
    spirv_val(&spv);
    let mut words = &spv[5..];
    let mut ops = Vec::new();
    while let Some(&header) = words.first() {
        ops.push(header as u16);
        words = &words[(header >> 16) as usize..];
    }
    assert_eq!(ops.iter().filter(|&&op| op == 95).count(), 1);
    assert!(ops.contains(&103));
    assert!(ops.contains(&252));
    assert!(!ops.iter().any(|op| (86..=94).contains(op)));
}

#[test]
fn ps5_discard_load_refuses_near_misses() {
    let first = 0xf000_0908;
    for (lo, hi, xy, wait, overwritten, reason) in [
        (
            first,
            0,
            false,
            true,
            false,
            "uninitialized VGPR coordinates",
        ),
        (first, 0, true, false, false, "IMAGE_LOAD wait"),
        (
            first,
            0,
            true,
            true,
            true,
            "image descriptor overwritten before use",
        ),
        (first, 1 << 30, true, true, false, "IMAGE_LOAD controls"),
        (first, 1 << 31, true, true, false, "IMAGE_LOAD controls"),
        (first ^ 8, 0, true, true, false, "IMAGE_LOAD controls"),
        (
            first | (1 << 13),
            0,
            true,
            true,
            false,
            "IMAGE_LOAD controls",
        ),
        (
            first | (1 << 12),
            0,
            true,
            true,
            false,
            "IMAGE_LOAD controls",
        ),
    ] {
        let err = ps5_discard_load(lo, hi, xy, wait, overwritten).unwrap_err();
        assert!(err.to_string().contains(reason), "expected {reason}: {err}");
    }
}

#[test]
fn ps5_graphics_execz_skips_only_lane_gated_writes() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    for stage in [Stage::Vertex, Stage::Pixel] {
        let vertex = stage == Stage::Vertex;
        let export = |reg| exp(if vertex { 12 } else { 0 }, 15, true, !vertex, [reg; 4]);
        let mut o = Options::graphics(stage, 0, 0);
        o.wave64 = true;
        for id in [0, 1] {
            let src = if vertex { v(0) } else { 128 + id };
            let prefix = [
                vop1(1, 3, src),
                vop1(1, 4, 128),
                sop1(4, 8, EXEC_LO),
                vopc(210, 129, 3),
                sopp(8, 1),
            ];
            let mut code = prefix.to_vec();
            code.extend([vop1(1, 4, 242), sop1(4, EXEC_LO, 8), export(4)]);
            let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
            let spv = Isa::Ps5.lower(&p, &o).expect("lane-local EXECZ region");
            spirv_val(&spv);
            let inv = Invocation {
                abi: abi(&[], 0),
                mem: vec![0; 4],
                inputs: if vertex {
                    vec![(builtin(1, 42), vec![id]), (builtin(1, 43), vec![0])]
                } else {
                    vec![]
                },
                outputs: vec![(if vertex { builtin(3, 0) } else { out_loc(0) }, 4)],
            };
            let out = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(out.outputs[0], [if id == 1 { ONE } else { 0 }; 4]);

            let mut observed = prefix.to_vec();
            observed.extend([
                sop1(3, 10, 242),
                sop1(4, EXEC_LO, 8),
                vop1(1, 4, 10),
                export(4),
            ]);
            let p = Isa::Ps5.decode_all(&prog(&observed)).unwrap();
            assert!(
                matches!(Isa::Ps5.lower(&p, &o), Err(LowerError::Unsupported(reason)) if reason.contains("observable guest wave placement"))
            );
        }
    }
}

#[test]
fn ps5_graphics_float_compares_project_to_predicates() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    for stage in [Stage::Vertex, Stage::Pixel] {
        let vertex = stage == Stage::Vertex;
        let export = |reg| exp(if vertex { 12 } else { 0 }, 15, true, !vertex, [reg; 4]);
        let decode = |code: &[Vec<u32>]| Isa::Ps5.decode_all(&prog(code)).unwrap();
        for (cmp, mask) in [
            (vopc(0xca, v(8), 10), VCC_LO),
            (vop3(0x22, 6, [v(8), v(10), 0]), 6),
        ] {
            let compare = |rhs| {
                vec![
                    vop1(1, 8, 128),
                    vop1(1, 9, 128),
                    vop1(1, 10, rhs),
                    vop1(1, 11, 128),
                    cmp.clone(),
                ]
            };
            for rhs in [128, 129] {
                let mut code = compare(if rhs == 128 { 128 } else { 255 });
                if rhs != 128 {
                    code[2].push(0x0000_3c00);
                }
                let mut observed = code.clone();
                observed.extend([vop1(1, 4, mask), export(4)]);
                code.extend([vop3(257, 4, [128, 242, mask]), export(4)]);
                for wide in [false, true] {
                    let mut o = Options::graphics(stage, 0, 0);
                    o.wave64 = wide;
                    let spv = Isa::Ps5
                        .lower(&decode(&code), &o)
                        .expect("projected float compare");
                    spirv_val(&spv);
                    let inv = Invocation {
                        abi: abi(&[], 0),
                        mem: vec![0; 4],
                        inputs: if vertex {
                            vec![(builtin(1, 42), vec![0]), (builtin(1, 43), vec![0])]
                        } else {
                            vec![]
                        },
                        outputs: vec![(if vertex { builtin(3, 0) } else { out_loc(0) }, 4)],
                    };
                    let out = execute_module(&spv, &o, &inv, [0; 3], 0);
                    assert_eq!(out.outputs[0], [if rhs == 128 { ONE } else { 0 }; 4]);
                    assert!(
                        matches!(Isa::Ps5.lower(&decode(&observed), &o), Err(LowerError::Unsupported(reason)) if reason.contains("observable guest wave placement"))
                    );
                }
            }
        }
    }
}

#[test]
fn ps5_wave64_graphics_compare_selects_only_the_current_lane() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    for stage in [Stage::Vertex, Stage::Pixel] {
        let vertex = stage == Stage::Vertex;
        let code = prog(&[
            vop1(1, 3, if vertex { v(0) } else { 129 }),
            vopc(194, 129, 3),
            vop1(1, 5, 242),
            vop2(1, 4, 128, 5),
            exp(if vertex { 12 } else { 0 }, 15, true, !vertex, [4; 4]),
        ]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let mut o = Options::graphics(stage, 0, 0);
        o.wave64 = true;
        let spv = Isa::Ps5.lower(&p, &o).expect("lane-local wave64 shader");
        let observes = prog(&[
            vopc(194, 129, 3),
            vop1(1, 4, VCC_LO),
            exp(if vertex { 12 } else { 0 }, 15, true, !vertex, [4; 4]),
        ]);
        let observes = Isa::Ps5.decode_all(&observes).unwrap();
        assert!(matches!(
            Isa::Ps5.lower(&observes, &o),
            Err(LowerError::Unsupported(reason))
                if reason == "ps5: observable guest wave placement requires a launch map"
        ));
        spirv_val(&spv);
        for id in [0, 1] {
            let inv = Invocation {
                abi: abi(&[], 0),
                mem: vec![0; 4],
                inputs: if vertex {
                    vec![(builtin(1, 42), vec![id]), (builtin(1, 43), vec![0])]
                } else {
                    vec![]
                },
                outputs: vec![(if vertex { builtin(3, 0) } else { out_loc(0) }, 4)],
            };
            let out = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(
                out.outputs[0],
                [if !vertex || id == 1 { ONE } else { 0 }; 4]
            );
        }
    }
}

#[test]
fn ps5_false_float_masks_lower_in_wave_compute() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ps5_live_v1};

    for op in [0x20, 0x30, 0xc8, 0xd8] {
        for cmp in [
            vec![0x7c000f02 | op << 17],
            vec![0xd400000a | op << 16, 0x902],
        ] {
            let p = Isa::Ps5.decode_all(&prog(&[cmp])).unwrap();
            for lanes in [32, 64] {
                let mut o = Options::compute_wave(8, [lanes, 1, 1], 0, 0);
                o.wave64 = lanes == 64;
                spirv_val(&lower_ps5_live_v1(&p, &o).unwrap());
            }
        }
    }
}

#[test]
fn ps5_false_ballot_overwrites_only_the_guest_mask() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    for op in [0, 0x20, 0x80, 0xa0, 0xc0, 0xc8, 0xe0] {
        for (cmp, dst) in [
            (vec![0x7c000f02 | op << 17], 106),
            (vec![0xd400000a | op << 16, 0x902], 10),
        ] {
            let kat = Isa::Ps5
                .decode_all(&prog(std::slice::from_ref(&cmp)))
                .unwrap();
            let binary = Isa::Ps5.lower(&kat, &options()).unwrap();
            let module = relift_gpu_spvi::Module::parse(&binary);
            for exec in [0, 0x8001_0042, u32::MAX] {
                let mut wave = Wave::new();
                wave.s[EXEC_LO as usize] = exec;
                wave.s[dst as usize] = u32::MAX;
                wave.s[dst as usize + 1] = 0xdead_beef;
                let out = run_module(&module, &wave);
                wave.s[dst as usize] = 0;
                assert_eq!(out, wave);
            }
            for stage in [Stage::Vertex, Stage::Pixel] {
                let vs = stage == Stage::Vertex;
                let code = prog(&[
                    sop1(4, dst, 193),
                    cmp.clone(),
                    vop1(1, 4, dst),
                    vop1(1, 5, dst + 1),
                    exp(if vs { 12 } else { 0 }, 15, true, !vs, [4, 5, 4, 5]),
                ]);
                let p = Isa::Ps5.decode_all(&code).unwrap();
                let inv = Invocation {
                    abi: abi(&[], 0),
                    mem: vec![0; 4],
                    inputs: if vs {
                        vec![(builtin(1, 42), vec![8]), (builtin(1, 43), vec![0])]
                    } else {
                        vec![]
                    },
                    outputs: vec![(if vs { builtin(3, 0) } else { out_loc(0) }, 4)],
                };
                for wide in [false, true] {
                    let mut o = Options::graphics(stage, 0, 0);
                    o.wave64 = wide;
                    let spv = Isa::Ps5.lower(&p, &o).unwrap();
                    spirv_val(&spv);
                    let hi = if wide { 0 } else { u32::MAX };
                    let r = execute_module(&spv, &o, &inv, [0; 3], 0);
                    assert_eq!(r.outputs[0], [0, hi, 0, hi]);
                }
            }
        }
    }
}

#[test]
fn ps5_false_cmpx_replaces_exec_but_not_vcc() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    for op in [0x10, 0x30, 0x90, 0xb0, 0xd0, 0xd8, 0xf0] {
        for cmp in [
            vec![0x7c000f02 | op << 17],
            vec![0xd400000a | op << 16, 0x902],
        ] {
            let kat = Isa::Ps5
                .decode_all(&prog(std::slice::from_ref(&cmp)))
                .unwrap();
            let binary = Isa::Ps5.lower(&kat, &options()).unwrap();
            let module = relift_gpu_spvi::Module::parse(&binary);
            for exec in [0, 0x8001_0042, u32::MAX] {
                let mut wave = Wave::new();
                wave.s[EXEC_LO as usize] = exec;
                wave.s[106] = 0x5555_aaaa;
                wave.s[10] = 0xdead_beef;
                let out = run_module(&module, &wave);
                wave.s[EXEC_LO as usize] = 0;
                assert_eq!(out, wave);
            }
            for stage in [Stage::Vertex, Stage::Pixel] {
                let vs = stage == Stage::Vertex;
                let inv = Invocation {
                    abi: abi(&[], 0),
                    mem: vec![0; 4],
                    inputs: if vs {
                        vec![(builtin(1, 42), vec![8]), (builtin(1, 43), vec![0])]
                    } else {
                        vec![]
                    },
                    outputs: vec![(if vs { builtin(3, 0) } else { out_loc(0) }, 4)],
                };
                for wide in [false, true] {
                    let mov = if wide { 4 } else { 3 };
                    let code = prog(&[
                        sop1(mov, 8, EXEC_LO),
                        vop1(1, 6, 129),
                        cmp.clone(),
                        vop1(1, 6, 130),
                        sop1(mov, 10, EXEC_LO),
                        sop1(mov, EXEC_LO, 8),
                        vop1(1, 4, 10),
                        vop1(1, 5, if wide { 11 } else { 10 }),
                        exp(if vs { 12 } else { 0 }, 15, true, !vs, [4, 5, 6, 6]),
                    ]);
                    let p = Isa::Ps5.decode_all(&code).unwrap();
                    let mut o = Options::graphics(stage, 0, 0);
                    o.wave64 = wide;
                    let spv = Isa::Ps5.lower(&p, &o).unwrap();
                    spirv_val(&spv);
                    assert_eq!(
                        execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
                        [0, 0, 1, 1]
                    );
                }
            }
        }
    }
}

#[test]
fn ps5_pos4_records_enabled_components_and_lanes() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut w = Wave::new();
    w.exp.fill(0xdead_beef);
    let exec = 0x8001_0042u32;
    w.s[EXEC_LO as usize] = exec;
    w.exported[16] = 1;
    w.done = 1;
    let regs = [3usize, 5, 7, 11];
    let words = prog(&[
        exp(12, 15, false, false, [0; 4]),
        exp(16, 5, true, false, [3, 5, 7, 11]),
    ]);
    let opt = Options {
        stage: Stage::Vertex,
        ..options()
    };
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let spv = Isa::Ps5
        .lower(&program, &opt)
        .expect("POS4 must lower in the answer buffer");
    spirv_val(&spv);
    let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
    assert_eq!(out.fault, 0);
    assert_eq!(out.done, 3);
    assert_eq!(out.exported[16], exec | 1);
    for (component, reg) in regs.into_iter().enumerate() {
        for lane in 0..32 {
            let expected = if exec & (1 << lane) != 0 && [0, 2].contains(&component) {
                w.v[reg][lane as usize]
            } else {
                0xdead_beef
            };
            assert_eq!(out.exp_at(16, component as u32, lane), expected);
        }
    }
    assert!(matches!(
        Isa::Ps5.lower(&program, &Options::graphics(Stage::Vertex, 0, 0)),
        Err(LowerError::Unsupported(why)) if why.starts_with("EXP")
    ));
}

#[test]
fn packed_half_rounds_toward_zero() {
    let cases = [
        (0, 0),
        (0x8000_0000, 0x8000),
        (0x3fff_ffff, 0x3fff),
        (0x337f_ffff, 0),
        (0x3380_0000, 1),
        (0xb87f_ffff, 0x83ff),
        (0x3880_0000, 0x0400),
        (0x7f7f_ffff, 0x7bff),
        (0xff7f_ffff, 0xfbff),
        (0x7f80_0000, 0x7c00),
        (0xff80_0000, 0xfc00),
        (0x7fc0_0000, 0x7e00),
        (0x7f80_0001, 0x7e00),
    ];
    let mut w = Wave::new();
    for (lane, &(bits, _)) in cases.iter().enumerate() {
        w.v[2][lane] = bits;
        w.v[3][lane] = ONE;
    }
    let words = prog(&[
        vop2(47, 0, v(2), 3),
        vop3m(303, 1, [v(3), v(2), int(0)], 0, 0, 0),
    ]);
    let out = run(&words, &w);
    for (lane, &(bits, half)) in cases.iter().enumerate() {
        assert_eq!(out.v[0][lane], 0x3c00_0000 | half, "{bits:x}");
        assert_eq!(out.v[1][lane], half << 16 | 0x3c00, "{bits:x}");
    }
}

#[test]
fn ngg_formatted_instance_indices() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_window};
    let mut code = [
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1, 0x4a0c0a10, 0x4a0e1011,
        0xe00c2000, 0x80020a06, 0xe00c2000, 0x80030e07, 0xbf8c0070, 0xf80008cf, 0x0d0c0b0a,
        0xf800020f, 0x11100f0e, 0xbf810000,
    ];
    let o = Options::graphics(Stage::Geometry, 10, 0);
    let lower = |words: &[u32]| lower_ngg_window(&Isa::Ps5.decode_all(words).unwrap(), &o);
    let mut users = vsharp(0x4000, 16, 4, 77, [4, 5, 6, 7], 1).to_vec();
    users.extend(vsharp(0x4040, 4, 5, 56, [4, 5, 6, 7], 0));
    users.extend([1, 3]);
    let mut inv = Invocation {
        abi: abi(&users, 0x4000),
        mem: vec![0; 21],
        inputs: vec![(builtin(1, 42), vec![2]), (builtin(1, 43), vec![2])],
        outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4)],
    };
    let pos = [f(3.0), f(-1.0), f(0.5), ONE];
    put(&mut inv.mem, 48, &pos);
    for direct in [true, false] {
        code[14] = if direct { 0x4a0c0a81 } else { 0x4a0c0a10 };
        code[15] = if direct { 0xbf800000 } else { 0x4a0e1011 };
        code[19] = if direct { 0x80030e08 } else { 0x80030e07 };
        let (spv, _) = lower(&code).unwrap();
        spirv_val(&spv);
        inv.mem[16..].fill(0);
        let first = if direct { 16 } else { 19 };
        inv.mem[first] = 0xffff00ff;
        inv.mem[first + 1] = 0xff00ff00;
        for (instance, color) in [(2, [ONE, 0, ONE, ONE]), (3, [0, ONE, 0, ONE])] {
            inv.inputs[1].1[0] = instance;
            let result = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(result.outputs[0], pos);
            assert_eq!(result.outputs[1], color);
            assert_eq!(result.abi[ABI_FAULT as usize], 0);
        }
    }
    let mut address = code.to_vec();
    address.splice(14..15, vop3(838, 6, [v(5), int(32), 16]));
    let (spv, _) = lower(&address).unwrap();
    spirv_val(&spv);
    let result = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(result.outputs[0], pos);
    assert_eq!(result.abi[ABI_FAULT as usize], 0);
    let mut early = code.to_vec();
    early.splice(20..20, vop3(838, 6, [v(5), int(1), v(10)]));
    assert!(lower(&early).unwrap_err().to_string().contains("pending"));
    let mut product = code.to_vec();
    product.splice(21..21, vop3(362, 10, [17, v(10), 0]));
    let (spv, _) = lower(&product).unwrap();
    spirv_val(&spv);
    let result = execute_module(&spv, &o, &inv, [0; 3], 0);
    let hi = ((u64::from(pos[0]) * 3) >> 32) as u32;
    assert_eq!(result.outputs[0], [hi, pos[1], pos[2], pos[3]]);
    for (dst, src) in [(10, v(5)), (6, v(10))] {
        let mut early = code.to_vec();
        early.splice(20..20, vop3(362, dst, [src, 17, 0]));
        assert!(lower(&early).unwrap_err().to_string().contains("pending"));
    }
    let mut constant = code.to_vec();
    constant.insert(15, 0x7e100280);
    let (spv, _) = lower(&constant).unwrap();
    spirv_val(&spv);
    let fixed = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(fixed.outputs[0], pos);
    assert_eq!(fixed.outputs[1], [ONE, 0, ONE, ONE]);
    assert_eq!(fixed.abi[ABI_FAULT as usize], 0);
    for s in [16, 17] {
        let mut clobber = code;
        clobber[6] = 0x8f008c18 | (s << 16);
        let err = lower(&clobber).unwrap_err().to_string();
        assert!(err.contains("NGG clobbered user data"), "{err}");
        let mut write = code.to_vec();
        write.insert(14, 0xbe800380 | (s << 16));
        assert!(lower(&write).is_err());
    }
    let mut overwrite = code.to_vec();
    overwrite.insert(14, 0x4a100a10);
    assert!(lower(&overwrite).is_err());
    for bad in [0x4a0e1012, 0x4a0e0e11, 0x4a0e1007] {
        code[15] = bad;
        assert!(lower(&code).is_err());
    }
}

#[test]
fn ngg_register_only_positions_and_parameters() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{NggParameters, lower_ngg_inline},
    };
    let mut o = Options::graphics(Stage::Geometry, 4, 0);
    o.float_mode = 0xc0;
    o.ieee = false;
    let lower = |words: &[u32], o: &Options| {
        let p = Isa::Ps5.decode_all(words).unwrap();
        lower_ngg_inline(&p, o, NggParameters::Dense)
    };
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 4],
        inputs: vec![(builtin(1, 42), vec![3]), (builtin(1, 43), vec![0])],
        outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4)],
    };
    for (op, src, expected) in [
        (5, v(5), f(3.0)),
        (6, v(5), f(3.0)),
        (7, 244, 2),
        (8, 245, (-2i32) as u32),
        (10, 242, 0x3c00),
        (11, int(0), 0),
        (12, 240, 1),
        (13, 241, u32::MAX),
        (17, v(5), f(3.0)),
        (18, v(5), 0),
        (19, v(5), 0),
        (20, v(5), 0),
    ] {
        for mad in [321, 331] {
            let mut words = prog(&[
                vec![
                    0x9390ff03, 0x80008, 0x8713ff03, 255, 0x8f118c10, 0x887c1311, 0xbf800000,
                    0xbf900009, 0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1,
                ],
                vop1(1, 6, int(0)),
                vop3(384 + op, 6, [src, 0, 0]),
                vop1(6, 7, v(5)),
                vop3(mad, 9, [244, v(7), 243]),
                exp(12, 15, true, false, [6, 7, 9, 7]),
                vop3(384 + op, 6, [src, 0, 0]),
                vop3(mad, 7, [240, v(9), 242]),
                exp(32, 15, false, false, [7, 9, 6, 9]),
            ]);
            let (spv, window) = lower(&words, &o).unwrap();
            assert!(window.is_none());
            spirv_val(&spv);
            let result = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(result.outputs[0], [expected, f(3.0), f(5.0), f(3.0)]);
            assert_eq!(result.outputs[1], [f(3.5), f(5.0), expected, f(5.0)]);
            for (at, bit) in [(15, 1 << 8), (18, 1 << 15), (22, 1 << 8), (25, 1 << 29)] {
                words[at] ^= bit;
                assert!(lower(&words, &o).is_err());
                words[at] ^= bit;
            }
            for src in [8, 106, 126, v(31)] {
                let mut bad = words.clone();
                bad[19] = (bad[19] & !(511 << 9)) | (src << 9);
                assert!(lower(&bad, &o).is_err());
            }
            for (float_mode, ieee) in [(0x30, false), (0xc0, true)] {
                let bad = Options {
                    float_mode,
                    ieee,
                    ..o.clone()
                };
                assert!(lower(&words, &bad).is_err());
            }
        }
    }
}

#[test]
fn ngg_packed_indexed_fetches() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_packed};
    let code = [
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1, 0x7e1e02f2, 0xe0082000,
        0x17020a00, 0xe0042000, 0x18030d00, 0xe00c2000, 0x19041000, 0xbf8c3f70, 0xf80008cf,
        0x0f0c0b0a, 0xf800020f, 0x13121110, 0xf8000213, 0xffff0e0d, 0xbf810000,
    ];
    let o = Options::graphics(Stage::Geometry, 4, 0);
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let (spv, _) = lower_ngg_packed(&program, &o, 3).unwrap();
    let lower = |words: &[u32]| lower_ngg_packed(&Isa::Ps5.decode_all(words).unwrap(), &o, 3);
    for reg in [0, 5, 8] {
        let mut hazard = code;
        hazard[16] = 0x17020000 | (reg << 8);
        assert!(lower(&hazard).is_err());
        let reg = reg.min(6);
        let mut final_fetch = code;
        final_fetch[20] = 0x19040000 | (reg << 8);
        final_fetch[25] = 0x03020100 + reg * 0x01010101;
        assert!(lower(&final_fetch).is_ok());
    }
    for (n, word) in [(14, 0x7e0a02f2), (16, 0x18020a00), (21, 0xbf800000)] {
        let mut invalid = code;
        invalid[n] = word;
        assert!(lower(&invalid).is_err());
    }
    spirv_val(&spv);
    let mut users = [
        vsharp(0x4000, 12, 2, 74, [4, 5, 6, 7], 1),
        vsharp(0x4020, 12, 2, 64, [5, 4, 0, 1], 0),
        vsharp(0x4040, 4, 2, 56, [5, 4, 7, 1], 1),
    ]
    .concat();
    users.extend([0, 0, 1, 4, 0, 8]);
    let mut inv = Invocation {
        abi: abi(&users, 0x4000),
        mem: vec![0; 20],
        inputs: vec![(builtin(1, 42), vec![1]), (builtin(1, 43), vec![2])],
        outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4)],
    };
    put(&mut inv.mem, 16, &[f(4.0), f(5.0), f(6.0)]);
    inv.mem[18] = 0x40ff8000;
    for (src, instance, expected) in [
        (128, 2, 0),
        (242, 2, ONE),
        (v(5), 2, 1),
        (v(8), 3, 1),
        (v(8), 2, 0),
    ] {
        inv.inputs[1].1[0] = instance;
        let mut moved = code;
        moved[14] = (moved[14] & !511) | src;
        let (binary, _) = lower(&moved).unwrap();
        spirv_val(&binary);
        let result = execute_module(&binary, &o, &inv, [0; 3], 0);
        assert_eq!(result.outputs[0], [f(4.0), f(5.0), f(6.0), expected]);
    }
    let result = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(result.outputs[0], [f(4.0), f(5.0), f(6.0), ONE]);
    assert_eq!(result.outputs[1], [0x3f008081, 0, 0x3e808081, ONE]);
    assert_eq!(result.abi[ABI_FAULT as usize], 0);
}

#[test]
fn ngg_indexed_format_values() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_window};
    let code = [
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1, 0xe0042000, 0x80020a05,
        0xe0082000, 0x80030c05, 0xe00c2000, 0x80041005, 0xbf8c0070, 0xf80008cf, 0x0e0d0b0a,
        0xf800020f, 0x13121110, 0xbf810000,
    ];
    let o = Options::graphics(Stage::Geometry, 12, 0);
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let (spv, _) = lower_ngg_window(&program, &o).unwrap();
    spirv_val(&spv);
    let desc = [
        vsharp(0x4000, 12, 2, 64, [5, 4, 0, 1], 0),
        vsharp(0x4018, 12, 2, 74, [4, 5, 6, 7], 1),
        vsharp(0x4030, 4, 2, 56, [5, 4, 7, 1], 1),
    ];
    let mut inv = Invocation {
        abi: abi(&desc.concat(), 0x4000),
        mem: vec![0; 14],
        inputs: vec![(builtin(1, 42), vec![1]), (builtin(1, 43), vec![0])],
        outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4)],
    };
    put(&mut inv.mem, 12, &[f(2.0), f(3.0), 0xdeadbeef]);
    put(&mut inv.mem, 36, &[f(4.0), f(5.0), f(6.0)]);
    inv.mem[13] = 0x40ff8000;
    let result = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(result.outputs[0], [f(3.0), f(2.0), f(5.0), f(6.0)]);
    assert_eq!(result.outputs[1], [0x3f008081, 0, 0x3e808081, ONE]);
    assert_eq!(result.abi[ABI_FAULT as usize], 0);
    inv.inputs[0].1[0] = 2;
    let past = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(past.outputs[0], [0; 4]);
    assert_eq!(past.outputs[1], [0, 0, 0, ONE]);
    assert_eq!(past.abi[ABI_FAULT as usize], 0);
    let mut constant = code.to_vec();
    constant.insert(14, 0x7e0a0281);
    let program = Isa::Ps5.decode_all(&constant).unwrap();
    let (spv, _) = lower_ngg_window(&program, &o).unwrap();
    spirv_val(&spv);
    let fixed = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(fixed.outputs, result.outputs);
    assert_eq!(fixed.abi[ABI_FAULT as usize], 0);
}

/// RDNA 2 Table 31: the instruction overrides both format and DST_SEL.
/// Swizzling the first pair or selecting constant one past the end is MUBUF only.
#[test]
fn ngg_typed_formats_override_descriptor() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_window};
    let code = [
        0x9398ff03, 0x80008, 0x871bff03, 255, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
        0x819a18c0, 0x90fe1ac1, 0xf8000941, 0, 0x819d1bc0, 0x90fe1dc1, 0xea012004, 0x80020a05,
        0xea522000, 0x80030c05, 0xe9c32000, 0x80041005, 0xbf8c0070, 0xf80008cf, 0x0e0d0b0a,
        0xf800020f, 0x13121110, 0xbf810000,
    ];
    let o = Options::graphics(Stage::Geometry, 12, 0);
    let lower = |words: &[u32]| lower_ngg_window(&Isa::Ps5.decode_all(words).unwrap(), &o);
    let (spv, _) = lower(&code).expect("NGG typed window");
    spirv_val(&spv);
    let desc = [
        vsharp(0x4000, 12, 2, 56, [5, 4, 0, 1], 0),
        vsharp(0x4018, 12, 2, 22, [4, 5, 6, 7], 1),
        vsharp(0x4030, 4, 2, 77, [5, 4, 7, 1], 1),
    ];
    let mut inv = Invocation {
        abi: abi(&desc.concat(), 0x4000),
        mem: vec![0xdeadbeef; 14],
        inputs: vec![(builtin(1, 42), vec![1]), (builtin(1, 43), vec![0])],
        outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4)],
    };
    put(&mut inv.mem, 16, &[f(2.0), f(3.0)]);
    put(&mut inv.mem, 36, &[f(4.0), f(5.0), f(6.0)]);
    inv.mem[13] = 0x40ff8000;
    let result = execute_module(&spv, &o, &inv, [0; 3], 0);
    let expected = [f(2.0), f(3.0), f(5.0), f(6.0)];
    assert_eq!(result.outputs[0], expected, "MTBUF XY");
    assert_eq!(result.outputs[1], [0, 0x3f008081, ONE, 0x3e808081]);
    assert_eq!(result.abi[ABI_FAULT as usize], 0);
    inv.inputs[0].1[0] = 2;
    let past = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(past.outputs[0], [0; 4]);
    assert_eq!(past.outputs[1], [0; 4]);
    assert_eq!(past.abi[ABI_FAULT as usize], 0);
    inv.inputs[0].1[0] = 1;
    let policy = ABI_USER_SGPR as usize + 11;
    inv.abi[policy] = 0x1104_d6da;
    let ignored = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(ignored.outputs, result.outputs);
    assert_eq!(ignored.abi[ABI_FAULT as usize], 0);
    inv.abi[policy] = 0x1100_0fac;
    let unbound = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(unbound.abi[ABI_FAULT as usize], fault::BUFFER_FORMAT);
    assert_eq!(unbound.outputs[1], [0; 4]);
    inv.abi[policy] = 0x1104_b041;
    inv.abi[policy - 2] = 16 << 16;
    inv.mem.resize(20, 0xdeadbeef);
    put(&mut inv.mem, 64, &[11, 22, 33, 44]);
    for (format, values) in [
        (20, [11, 0, 0, 0]),
        (62, [11, 22, 0, 0]),
        (72, [11, 22, 33, 0]),
        (75, [11, 22, 33, 44]),
    ] {
        let mut words = code;
        words[18] = 0xe803_2000 | (format << 19);
        let (module, _) = lower(&words).unwrap();
        spirv_val(&module);
        let got = execute_module(&module, &o, &inv, [0; 3], 0);
        assert_eq!(got.outputs[1], values);
        assert_eq!(got.abi[ABI_FAULT as usize], 0);
    }
    for (at, word) in [
        (14, 0xea012002),
        (14, 0xea013000),
        (14, 0xea016000),
        (14, 0xebf92000),
        (15, 0x80820a05),
        (15, 0x81020a05),
        (15, 0x80010a05),
        (15, 0x8002ff05),
        (15, 0x80020a04),
        (17, 0x80030c0a),
        (20, 0xbf800000),
    ] {
        let mut bad = code;
        bad[at] = word;
        assert!(lower(&bad).is_err(), "{at}: {word:x}");
    }
}

#[test]
fn ngg_integer_words() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let o = Options::graphics(Stage::Geometry, 0, 0);
    let lower = |body| {
        let words = prog(&[
            vec![
                0x9390ff03, 0x80008, 0x8713ff03, 255, 0x8f118c10, 0x887c1311, 0xbf800000,
                0xbf900009, 0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1,
            ],
            vop1(1, 6, int(-1)),
            body,
            exp(13, 4, false, false, [0, 0, 8, 0]),
            exp(12, 15, true, false, [6; 4]),
        ]);
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), &o)
    };
    let mut inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 4],
        inputs: vec![(builtin(1, 42), vec![0]), (builtin(1, 43), vec![0])],
        outputs: vec![(builtin(3, 0), 4)],
    };
    for (body, expected) in [
        (vec![0xd7470006, 0x02090305], 0x00000204),
        (vec![0xd76f0006, 0x02050505], 0x00000201),
        (vec![0xd7720006, 0x02090305], 0x00000083),
        (vec![0x380c0a81], 0x00000081),
        (vec![0x260c0a82], 0x00000002),
        (vec![0xd7640006, 0x02020b06], 0x000000a0),
        (vec![0x300c0c81], 0xffffffff),
        (vec![0x2c0c0a81], 0x00000040),
        (vec![0x340c0a81], 0x00000100),
        (vec![0x360c0a81], 0x00000000),
        (vec![0x4a0c0a81], 0x00000081),
        (vec![0xd5030006, 0x0201e8f2], 0x40400000),
        (vec![0xd5040006, 0x0201e8f2], 0xbf800000),
        (vec![0xd5050006, 0x0201e8f2], 0x3f800000),
        (vec![0xd5080006, 0x0201e8f2], 0x40000000),
        (vec![0xd50f0006, 0x0201e8f2], 0x3f800000),
        (vec![0xd5100006, 0x0201e8f2], 0x40000000),
        (vec![0xd5570006, 0x03c1e8f2], 0x3f800000),
        (vec![0x7e0c48f1], 0xbf800000),
        (vec![0x7e0c46f0], 0x00000000),
        (vec![0x7e0c42f0], 0x00000000),
        (vec![0x7e0c10f4], 0x00000002),
        (vec![0x7e0c0b05], 0x43000000),
        (vec![0x7e0c0d05], 0x43000000),
        (vec![0xd52f0006, 0x0201e8f2], 0x40003c00),
        (vec![0xd58a0006, 0x020100f2], 0xffff3c00),
        (vec![0xd58b0006, 0x020100f2], 0x3f800000),
        (vec![0xd5390006, 0x0201e8f2], 0xffff4000),
        (vec![0x7e0c2306], 0x437f0000),
        (vec![0x7e0c2506], 0x437f0000),
        (vec![0x7e0c2706], 0x437f0000),
        (vec![0x7e0c2906], 0x437f0000),
        (vec![0x8da88080, 0x380c0a28], 0xffffffff),
        (vec![0x912881c2, 0x380c0a28], 0xffffffff),
        (vec![0x83288182, 0x380c0a28], 0x00000081),
        (vec![0x92288181, 0x380c0a28], 0x00000082),
        (vec![0x9428ff82, 0x00020000, 0x380c0a28], 0xfffffffe),
        (vec![0x7e0c02f2, 0x400c0cf2, 0x40000000], 0x40400000),
        (vec![0x7e0c02f2, 0x420c0cf2, 0x40000000], 0x40400000),
        (vec![0x7d840aff, 0x00012345, 0x020c0d05], 0x00000080),
        (
            vec![0xd4c2006a, 0x02020aff, 0x00012345, 0xd5010006, 0x01aa0d05],
            0x00000080,
        ),
        (vec![0x7e0c0305], 0x80),
        (vec![0xd7710006, 0x020e0d05], 0x83),
        (vec![0xd5490006, 0x021d0305], 0xffffffc0),
        (vec![0xd54a0006, 0x020e0d05], 0x83),
        (vec![0x4c0c0d05], 0x81),
        (
            vec![
                0xb0280002, 0xb8280003, 0x93298228, 0x992a2928, 0xd7460006, 0x00a90305,
            ],
            0x000c0106,
        ),
    ] {
        let spv = lower(body).unwrap();
        spirv_val(&spv);
        inv.inputs[0].1[0] = 0x80;
        assert_eq!(
            execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
            [expected; 4]
        );
    }
    for sub in [vec![0x4e0c0d05], vec![0xd5270006, 0x02020d05]] {
        let spv = lower(sub).unwrap();
        spirv_val(&spv);
        for a in [0u32, 1, 0x80000000, u32::MAX] {
            inv.inputs[0].1[0] = a;
            assert_eq!(
                execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
                [u32::MAX.wrapping_sub(a); 4]
            );
        }
    }
    assert!(
        lower(vec![0xd5278006, 0x02020d05])
            .unwrap_err()
            .to_string()
            .contains("V_SUBREV_NC_U32")
    );
    let spv = lower(vec![0xd7460006, 0x04194305]).unwrap();
    spirv_val(&spv);
    for a in [0u32, 1, 0x80000000, u32::MAX] {
        inv.inputs[0].1[0] = a;
        let expected = a.wrapping_shl(33).wrapping_add(u32::MAX);
        assert_eq!(
            execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
            [expected; 4]
        );
    }
    for bad in [
        vec![0xd7460006, 0x041d4305],
        vec![0xd7460008, 0x04194305],
        vec![0xd7460106, 0x04194305],
        vec![0xd7460006, 0x0c194305],
    ] {
        assert!(
            lower(bad)
                .unwrap_err()
                .to_string()
                .contains("V_LSHL_ADD_U32")
        );
    }
}

#[test]
fn ngg_mul_hi_words() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let o = Options::graphics(Stage::Geometry, 0, 0);
    let lower = |mul| {
        let words = prog(&[
            vec![
                0x9390ff03, 0x80008, 0x8713ff03, 255, 0x8f118c10, 0x887c1311, 0xbf800000,
                0xbf900009, 0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1,
            ],
            vop1(1, 6, int(-1)),
            mul,
            exp(13, 4, false, false, [0, 0, 8, 0]),
            exp(12, 15, true, false, [6; 4]),
        ]);
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), &o)
    };
    let mut inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 4],
        inputs: vec![(builtin(1, 42), vec![0]), (builtin(1, 43), vec![0])],
        outputs: vec![(builtin(3, 0), 4)],
    };
    let values = [0u32, 1, 0x80000000, u32::MAX];
    for b in values {
        let mut mul = vop3(362, 6, [v(5), LIT, 0]);
        mul.push(b);
        let spv = lower(mul).unwrap();
        spirv_val(&spv);
        for a in values {
            inv.inputs[0].1[0] = a;
            let hi = ((u64::from(a) * u64::from(b)) >> 32) as u32;
            assert_eq!(
                execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
                [hi; 4]
            );
        }
    }
    for src in [[v(6), v(6), 0], [int(-1), v(6), int(0)]] {
        let spv = lower(vop3(362, 6, src)).unwrap();
        assert_eq!(
            execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
            [u32::MAX - 1; 4]
        );
    }
    for bad in [
        vop3(362, 6, [v(7), v(6), 0]),
        vop3(362, 6, [v(6), 8, 0]),
        vop3(362, 8, [v(6), v(6), 0]),
        vop3m(362, 6, [v(6), v(6), 0], 0, 1, 0),
    ] {
        assert!(lower(bad).unwrap_err().to_string().contains("V_MUL_HI_U32"));
    }
}

#[test]
fn ngg_entry_exec_exact_partial_triangle() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let words = prog(&[
        sop1(4, EXEC_LO, int(-1)),
        sop1(4, 24, EXEC_LO),
        vop1(1, 7, 24),
        vop1(1, 9, 242),
        vec![
            0x9390_ff03,
            0x80008,
            0x8713_ff03,
            255,
            0x8f11_8c10,
            0x887c_1311,
            0xbf90_0009,
            0x8192_10c0,
            0x90fe_12c1,
            0xf800_0941,
            0,
            0x8195_13c0,
            0x90fe_15c1,
        ],
        vop1(5, 6, v(5)),
        vop1(5, 10, v(7)),
        exp(12, 15, true, false, [6, 10, 6, 9]),
        exp(32, 15, false, false, [10, 6, 9, 10]),
    ]);
    let o = Options::graphics(Stage::Geometry, 0, 0);
    let lower = |w: &[u32]| Isa::Ps5.lower(&Isa::Ps5.decode_all(w).unwrap(), &o);
    let spv = lower(&words).unwrap();
    spirv_val(&spv);
    for index in 0..3 {
        let inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![0; 4],
            inputs: vec![(builtin(1, 42), vec![index]), (builtin(1, 43), vec![0])],
            outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4)],
        };
        let r = execute_module(&spv, &o, &inv, [0; 3], 0);
        let x = f(index as f32);
        assert_eq!(r.outputs[0], [x, f(-1.0), x, ONE]);
        assert_eq!(r.outputs[1], [f(-1.0), x, ONE, f(-1.0)]);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
    }
    for (at, bad) in [
        (0, sop1(4, EXEC_LO, int(1))),
        (1, sop1(4, 24, 26)),
        (2, vop1(1, 7, 25)),
        (2, vop1(1, 0, EXEC_LO)),
        (2, vop1(5, 7, v(5))),
    ] {
        let mut changed = words.clone();
        changed[at] = bad[0];
        assert!(lower(&changed).is_err());
    }
}

#[test]
fn ngg_wave_allocation_projection() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_passthrough};
    let prefix = [0xbefe04c1, 0x9390ff03, 0x80008, 0x8713ff03, 255];
    let suffix = [
        0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1, 0x7e140b05, 0x7e1802f2,
        0xf80000d4, 0x00080000, 0xf80008cf, 0x0c0a0c0a, 0xbf810000,
    ];
    let lower = |arm: &[u32]| {
        let code = [&prefix[..], arm, &suffix].concat();
        let program = Isa::Ps5.decode_all(&code).unwrap();
        lower_ngg_passthrough(&program, &Options::graphics(Stage::Geometry, 0, 0))
    };
    let mut arm = [
        0x93eaff03, 0x40018, 0xbf850003, 0x8f118c10, 0x887c1311, 0xbf900009,
    ];
    assert_eq!(lower(&arm).unwrap(), lower(&arm[3..]).unwrap());
    for (at, bad) in [
        (2, 0xbf840003),
        (2, 0xbf850002),
        (2, 0xbf850004),
        (2, 0xbf85ffff),
        (2, 0xbf857fff),
        (3, 0x7e100280),
        (4, 0x887c1011),
        (5, 0xbf900002),
    ] {
        let mut altered = arm;
        altered[at] = bad;
        assert!(lower(&altered).is_err(), "accepted {bad:#x}");
    }
    arm[3] = 0x8f108c10;
    arm[4] = 0x887c1310;
    assert!(lower(&arm).is_err());
    let lds = [0x93eaff03, 0x40018, 0xbf850002, 0xd8340000, 0x501];
    let err = lower(&lds).unwrap_err();
    assert!(err.to_string().contains("NGG LDS/repack unproved"), "{err}");
}

#[test]
fn ngg_wave_index_projection() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::lower_ngg_passthrough};
    let body = prog(&[
        vec![0x9390_ff03, 0x80008, 0x8713_ff03, 255],
        sop2(30, 17, 16, int(12)),
        sop2(16, 124, 17, 19),
        sopp(16, 9),
        sop2(3, 18, int(64), 16),
        sop2(33, EXEC_LO, int(-1), 18),
        exp(20, 1, true, false, [0; 4]),
        sop2(3, 21, int(64), 19),
        sop2(33, EXEC_LO, int(-1), 21),
        vop1(5, 6, v(5)),
        vop1(1, 9, 242),
        exp(13, 4, false, false, [0, 0, 8, 0]),
        exp(12, 15, true, false, [6, 9, 6, 9]),
    ]);
    let lower = |prefix: &[u32]| {
        let words = [prefix, &body].concat();
        let program = Isa::Ps5.decode_all(&words).unwrap();
        lower_ngg_passthrough(&program, &Options::graphics(Stage::Geometry, 0, 0))
    };
    let control = lower(&[]).unwrap();
    let full = 0xbefe_04c1;
    let extract = 0x9398_ff03;
    let field = 0x40018;
    assert_eq!(lower(&[full, extract, field]).unwrap(), control);
    let copied = [full, 0xbe99_0303, 0x9398_ff19, field];
    assert_eq!(lower(&copied).unwrap(), control);
    for prefix in [
        vec![extract, field],
        vec![full, extract, field + 1],
        vec![full, extract, 0x50018],
        vec![full, 0x9398_ff04, field],
        vec![full, 0x93ec_ff03, field],
        vec![full, 0x93fc_ff03, field],
        vec![full, 0x9383_ff03, field],
        vec![full, 0xbe98_047e, extract, field, 0x7e0e_0218],
    ] {
        assert!(lower(&prefix).is_err());
    }
    for half in [106, 107] {
        let write = 0x9380_ff03 | half << 16;
        let copy = 0xbe98_0300 | half;
        let other = 0xbe98_0300 | (half ^ 1);
        assert_eq!(lower(&[full, write, field, copy]).unwrap(), control);
        assert!(lower(&[full, write, field, other]).is_err());
        assert!(lower(&[full, write, field, 0x7e0e_0200 | half]).is_err());
        let err = lower(&[full, write, field, 0xbf85_0001, 0xbf80_0000]).unwrap_err();
        assert!(err.to_string().contains("NGG wave index SCC"), "{err}");
    }
    for branch in [0xbf84_0001, 0xbf85_0001] {
        let err = lower(&[full, extract, field, 0xbe99_0318, branch, 0xbf80_0000]).unwrap_err();
        assert!(err.to_string().contains("NGG wave index SCC"), "{err}");
    }
}

#[test]
fn single_wave_ngg_passthrough() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let words = prog(&[
        vec![0x9390_ff03, 0x80008],
        vec![0x8713_ff03, 255],
        sop2(30, 17, 16, int(12)),
        sop2(16, 124, 17, 19),
        sopp(16, 9),
        sop2(3, 18, int(64), 16),
        sop2(33, EXEC_LO, int(-1), 18),
        exp(20, 1, true, false, [0; 4]),
        sop2(3, 21, int(64), 19),
        sop2(33, EXEC_LO, int(-1), 21),
        vop1(5, 6, v(5)),
        vop1(1, 9, 242),
        exp(13, 4, false, false, [0, 0, 8, 0]),
        exp(12, 15, true, false, [6, 9, 6, 9]),
    ]);
    let o = Options::graphics(Stage::Geometry, 0, 0);
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let spv = Isa::Ps5.lower(&program, &o).unwrap();
    spirv_val(&spv);
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 4],
        inputs: vec![(builtin(1, 42), vec![2]), (builtin(1, 43), vec![0])],
        outputs: vec![(builtin(3, 0), 4)],
    };
    let mut inv = inv;
    for vertex in 0..63 {
        inv.inputs[0].1[0] = vertex;
        let x = f(vertex as f32);
        assert_eq!(
            execute_module(&spv, &o, &inv, [0; 3], 0).outputs[0],
            [x, ONE, x, ONE]
        );
    }
    let mut selected = words.clone();
    selected.splice(15..15, [0x7d84_0a80, 0x020c_1306]);
    let lower = |words: &[u32]| Isa::Ps5.lower(&Isa::Ps5.decode_all(words).unwrap(), &o);
    let predicated = lower(&selected).unwrap();
    spirv_val(&predicated);
    for vertex in [0, 1, 2, 31, 32, 62] {
        inv.inputs[0].1[0] = vertex;
        let x = if vertex == 0 { ONE } else { f(vertex as f32) };
        assert_eq!(
            execute_module(&predicated, &o, &inv, [0; 3], 0).outputs[0],
            [x, ONE, x, ONE]
        );
    }
    selected[15] = 0x7d84_0080;
    assert!(lower(&selected).is_err());
    selected.remove(15);
    assert!(lower(&selected).is_err());
    selected[15] = 0x7e0c_026a;
    assert!(
        matches!(lower(&selected), Err(LowerError::Unsupported(e)) if e.contains("NGG lane packing"))
    );
    for (at, bit) in [
        (1, 1),
        (5, 1),
        (6, 1),
        (8, 1),
        (10, 1),
        (12, 1),
        (16, 1 << 16),
    ] {
        let mut bad = words.clone();
        bad[at] ^= bit;
        let p = Isa::Ps5.decode_all(&bad).unwrap();
        assert!(Isa::Ps5.lower(&p, &o).is_err(), "word {at}");
    }
}

/// A V#: `dst` the four DST_SEL fields, `oob` OOB_SELECT.
fn vsharp(base: u32, stride: u32, num: u32, format: u32, dst: [u32; 4], oob: u32) -> [u32; 4] {
    [
        base,
        stride << 16,
        num,
        dst[0] | dst[1] << 3 | dst[2] << 6 | dst[3] << 9 | format << 12 | 1 << 24 | oob << 28,
    ]
}

fn put(mem: &mut [u32], byte: u32, words: &[u32]) {
    let at = (byte / 4) as usize;
    mem[at..at + words.len()].copy_from_slice(words);
}

fn f(x: f32) -> u32 {
    x.to_bits()
}

/// Vertex `i`'s RGBA32F attribute.
fn attr(i: u32) -> [u32; 4] {
    [
        f(i as f32),
        f(2.0 * i as f32 + 0.25),
        f(-(i as f32)),
        f(1.5),
    ]
}

/// The vertex program: V# from the user-SGPR pointer s[0:1], the
/// attribute of the vertex index in v0, then POS0 (done) and two
/// parameters, the second with only X and Y enabled.
fn vertex_program() -> Vec<u32> {
    prog(&[
        smem(2, 4, 0, NULL, 0),
        sopp(12, 0),
        mubuf_x(3, 4, 0, 1, int(0), 0, IDXEN),
        vop1(6, 8, v(0)),
        vop1(6, 9, v(3)),
        exp(12, 0xf, true, false, [4, 5, 6, 7]),
        exp(32, 0xf, false, false, [8, 9, 6, 7]),
        exp(33, 0x3, false, false, [4, 8, 0, 0]),
    ])
}

#[test]
fn vertex_program_disassembles() {
    let p = vertex_program();
    assert_eq!(dis(&p[0..2]), "s_load_dwordx4 s[4:7], s[0:1], null");
    assert_eq!(
        dis(&p[3..5]),
        "buffer_load_format_xyzw v[4:7], v0, s[4:7], 0 idxen"
    );
    assert_eq!(dis(&p[7..9]), "exp pos0, v4, v5, v6, v7 done");
    assert_eq!(dis(&p[9..11]), "exp param0, v8, v9, v6, v7");
    assert_eq!(dis(&p[11..13]), "exp param1, v4, v8, off, off");
}

/// Known-answer form: 24 vertices of RGBA32F, stride 16, structured
/// OOB_SELECT 1, so lanes 24 and up read zero; lane 3 is off.
#[test]
fn vertex_fetch_and_exports() {
    let exec = 0xffff_fff7;
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = exec;
    w.s[0] = 0x40;
    w.s[1] = 0;
    put(
        &mut w.mem,
        0x40,
        &vsharp(0x400, 16, 24, 77, [4, 5, 6, 7], 1),
    );
    for i in 0..24 {
        put(&mut w.mem, 0x400 + 16 * i, &attr(i));
    }
    w.splat(3, 7);
    let o = Options {
        stage: Stage::Vertex,
        ..options()
    };
    let w2 = run_with(&vertex_program(), &w, &o);
    for l in 0..32u32 {
        let on = exec >> l & 1 == 1;
        let a = if l < 24 { attr(l) } else { [0; 4] };
        for c in 0..4 {
            assert_eq!(w2.exp_at(12, c, l), if on { a[c as usize] } else { 0 });
        }
        let p0 = [f(l as f32), f(7.0), a[2], a[3]];
        for c in 0..4 {
            assert_eq!(w2.exp_at(32, c, l), if on { p0[c as usize] } else { 0 });
        }
        let p1 = [a[0], f(l as f32), 0, 0];
        for c in 0..4 {
            assert_eq!(w2.exp_at(33, c, l), if on { p1[c as usize] } else { 0 });
        }
    }
    assert_eq!(w2.exported[12], exec);
    assert_eq!(w2.exported[32], exec);
    assert_eq!(w2.exported[33], exec);
    assert_eq!(w2.done, 2);
    assert_eq!(w2.valid, 0);
    assert_eq!(w2.fault, 0);
}

/// RGBA8 UNORM with DST_SEL (B, G, R, 1), XY and XYZ loads, raw
/// OOB_SELECT 3 (the element's last byte against NUM_RECORDS in bytes),
/// 32_32 FLOAT with (X, Y, 0, 1), 8 SINT and a format outside the subset.
#[test]
fn format_loads() {
    let mut w = Wave::new();
    for l in 0..32u32 {
        w.mem[0x100 + l as usize] = 0x80ff_0100 | ((l * 0x0101_0101) ^ 0x0c30_c30c);
        w.mem[0x200 + 2 * l as usize] = f(l as f32 * 0.5);
        w.mem[0x201 + 2 * l as usize] = f(-(l as f32));
        w.mem[0x300 + l as usize] = 0xffff_ff00 | (l * 9);
    }
    w.s[8..12].copy_from_slice(&vsharp(0x400, 4, 0x70, 56, [6, 5, 4, 1], 3));
    w.s[12..16].copy_from_slice(&vsharp(0x800, 8, 32, 64, [4, 5, 0, 1], 1));
    w.s[16..20].copy_from_slice(&vsharp(0xc00, 4, 32, 6, [4, 0, 0, 1], 1));
    w.s[20..24].copy_from_slice(&vsharp(0xc00, 4, 32, 13, [4, 5, 6, 7], 1));
    for l in 0..32u32 {
        w.v[0][l as usize] = l;
    }
    let code = prog(&[
        mubuf_x(3, 4, 0, 2, int(0), 0, IDXEN),
        mubuf_x(1, 8, 0, 2, int(0), 0, IDXEN),
        mubuf_x(3, 12, 0, 3, int(0), 0, IDXEN),
        mubuf_x(3, 16, 0, 4, int(0), 0, IDXEN),
        mubuf_x(2, 20, 0, 5, int(0), 0, IDXEN),
    ]);
    assert_eq!(
        dis(&code[2..4]),
        "buffer_load_format_xy v[8:9], v0, s[8:11], 0 idxen"
    );
    assert_eq!(
        dis(&code[8..10]),
        "buffer_load_format_xyz v[20:22], v0, s[20:23], 0 idxen"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let lu = l as usize;
        let t = w.mem[0x100 + lu];
        let ch = |k: u32| norm_f32(t >> (8 * k) & 0xff, 8, false);
        let inside = 4 * l + 4 <= 0x70;
        let want = if inside {
            [ch(2), ch(1), ch(0), ONE]
        } else {
            [0, 0, 0, ONE]
        };
        assert_eq!(
            w2.v[4..8].iter().map(|r| r[lu]).collect::<Vec<_>>(),
            want,
            "lane {l}"
        );
        assert_eq!([w2.v[8][lu], w2.v[9][lu]], [want[0], want[1]]);
        let want = [w.mem[0x200 + 2 * lu], w.mem[0x201 + 2 * lu], 0, ONE];
        assert_eq!(w2.v[12..16].iter().map(|r| r[lu]).collect::<Vec<_>>(), want);
        let s8 = (l * 9) as u8 as i8 as i32 as u32;
        assert_eq!(
            w2.v[16..20].iter().map(|r| r[lu]).collect::<Vec<_>>(),
            [s8, 0, 0, 1]
        );
        assert_eq!([w2.v[20][lu], w2.v[21][lu], w2.v[22][lu]], [0, 0, 0]);
    }
    assert_eq!(w2.fault, fault::IMAGE);
}

/// Parameters of two primitives: lanes of quads 0 and 1 use primitive 0
/// and the rest primitive 1 (M0's new_prim_mask has quad 2's bit).
fn pixel_wave() -> Wave {
    let mut w = Wave::new();
    w.s[2] = 0x2_0000 | 0x40;
    for p in 0..2u32 {
        for c in 0..4u32 {
            let k = (p * 4 + c) as f32;
            w.set_param(p, 0, c, [f(0.5 + k), f(-1.25 * k), f(0.125 + k * 0.75)]);
            w.set_param(p, 1, c, [f(3.0 - k), f(0.1 * k), f(k * k)]);
        }
    }
    for l in 0..32u32 {
        w.v[0][l as usize] = f(l as f32 / 32.0 + 0.01);
        w.v[1][l as usize] = f(0.75 - l as f32 / 64.0);
    }
    w
}

fn pixel_program() -> Vec<u32> {
    prog(&[
        sop1(3, M0, 2),
        vintrp(0, 4, 0, 0, 0),
        vintrp(1, 4, 1, 0, 0),
        vintrp(0, 5, 0, 0, 1),
        vintrp(1, 5, 1, 0, 1),
        vintrp(2, 6, 2, 1, 3),
        vintrp(2, 7, 0, 1, 2),
        exp(0, 0xf, true, true, [4, 5, 6, 7]),
    ])
}

/// P1 then P2, each fused, as §10.4.2 gives them.
fn interp(p: [u32; 3], i: u32, j: u32) -> u32 {
    let g = |x: u32| f32::from_bits(x);
    let d = g(p[1]).mul_add(g(i), g(p[0]));
    g(p[2]).mul_add(g(j), d).to_bits()
}

#[test]
fn pixel_program_disassembles() {
    let p = pixel_program();
    assert_eq!(dis(&p[1..2]), "v_interp_p1_f32_e32 v4, v0, attr0.x");
    assert_eq!(dis(&p[2..3]), "v_interp_p2_f32_e32 v4, v1, attr0.x");
    assert_eq!(dis(&p[5..6]), "v_interp_mov_f32_e32 v6, p0, attr1.w");
    assert_eq!(dis(&p[6..7]), "v_interp_mov_f32_e32 v7, p10, attr1.z");
    assert_eq!(dis(&p[7..9]), "exp mrt0, v4, v5, v6, v7 done vm");
}

#[test]
fn pixel_interpolation_and_colour_export() {
    let exec = 0xfff0_ff0f;
    let mut w = pixel_wave();
    w.s[EXEC_LO as usize] = exec;
    let o = Options {
        stage: Stage::Pixel,
        ..options()
    };
    let w2 = run_with(&pixel_program(), &w, &o);
    let param = |p: u32, a: u32, c: u32| {
        let at = (((p * 33 + a) * 4 + c) * 3) as usize;
        [w.param[at], w.param[at + 1], w.param[at + 2]]
    };
    for l in 0..32u32 {
        let on = exec >> l & 1 == 1;
        let p = if l / 4 >= 2 { 1 } else { 0 };
        let (i, j) = (w.v[0][l as usize], w.v[1][l as usize]);
        let want = [
            interp(param(p, 0, 0), i, j),
            interp(param(p, 0, 1), i, j),
            param(p, 1, 3)[0],
            param(p, 1, 2)[1],
        ];
        for c in 0..4 {
            assert_eq!(
                w2.exp_at(0, c, l),
                if on { want[c as usize] } else { 0 },
                "{l} {c}"
            );
        }
        if on {
            assert_eq!(w2.v[4][l as usize], want[0]);
        }
    }
    assert_eq!(w2.exported[0], exec);
    assert_eq!(w2.valid, exec);
    assert_eq!(w2.done, 1);
}

/// Z, NULL with only the valid mask, a compressed export and a reserved
/// target.
#[test]
fn export_targets() {
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xff;
    let code = prog(&[
        exp(8, 1, false, false, [9, 0, 0, 0]),
        sop1(3, EXEC_LO, int(3)),
        exp(9, 0, true, true, [0; 4]),
    ]);
    assert_eq!(dis(&code[0..2]), "exp mrtz, v9, off, off, off");
    assert_eq!(dis(&code[3..5]), "exp null, off, off, off, off done vm");
    let w2 = run(&code, &w);
    for l in 0..32 {
        assert_eq!(w2.exp_at(8, 0, l), if l < 8 { 9 << 16 | l } else { 0 });
    }
    assert_eq!(w2.valid, 3);
    assert_eq!(w2.done, 1);
    for (code, why) in [
        (prog(&[vec![0xf800_040f, 0x0403_0201]]), "EXP"),
        (prog(&[exp(10, 0xf, false, false, [0; 4])]), "EXP"),
        (prog(&[vintrp(2, 4, 3, 0, 0)]), "V_INTERP_MOV_F32"),
    ] {
        match lower_with(&code, &options()) {
            Err(LowerError::Unsupported(m)) => assert!(m.starts_with(why), "{m}"),
            Ok(_) => panic!("{why} lowered"),
        }
    }
}

fn abi(user: &[u32], base: u64) -> [u32; ABI_WORDS as usize] {
    let mut a = [0; ABI_WORDS as usize];
    a[ABI_USER_SGPR as usize..ABI_USER_SGPR as usize + user.len()].copy_from_slice(user);
    a[ABI_BASE_INSTANCE as usize] = 2;
    a[ABI_MEMORY_BASE as usize] = base as u32;
    a[ABI_MEMORY_BASE as usize + 1] = (base >> 32) as u32;
    a
}

#[test]
fn native_branches_read_the_live_exec_mask() {
    let options = Options::graphics(Stage::Vertex, 3, 0);
    let code = prog(&[
        sop1(3, EXEC_LO, int(0)),
        sop1(3, EXEC_LO, 2),
        sop1(3, 3, int(7)),
        sopp(9, 1),
        sop1(3, 3, int(5)),
        sop1(3, EXEC_LO, int(1)),
        vop1(1, 4, 3),
        global(28, 0, 0, 4, 0, 0),
    ]);
    for mask in [0, 1] {
        let inv = Invocation {
            abi: abi(&[0x4000, 0, mask], 0x4000),
            mem: vec![0],
            inputs: vec![(builtin(1, 42), vec![0]), (builtin(1, 43), vec![0])],
            outputs: vec![],
        };
        let r = run_graphics(&code, &options, &inv);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
        assert_eq!(r.mem, [if mask == 0 { 5 } else { 7 }]);
    }
}

/// A single work-item uses the runtime's two-buffer ABI, not the oracle wave.
#[test]
fn compute_one_invocation_stores_through_user_sgprs() {
    let base = 0x1_0000_4000u64;
    let code = prog(&[vop1(1, 4, 2), global(28, 0, 0, 4, 0, 0)]);
    let o = Options::compute_one(3);
    let fixture: Vec<u32> = include_str!("../../../../runtime/guests/orbis/tests/compute_spv.inc")
        .split(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(|s| u32::from_str_radix(s.strip_prefix("0x").unwrap(), 16).unwrap())
        .collect();
    assert_eq!(
        lower_with(&code, &o).unwrap(),
        fixture,
        "regenerate with the orbis_compute example"
    );
    assert!(lower_with(&prog(&[vop1(2, 1, v(0))]), &o).is_err());
    assert!(lower_with(&code, &Options::compute_one(17)).is_err());
    let mut early = vec![0xbf89_0001, 0xbf81_0000];
    early.extend_from_slice(&code);
    assert!(lower_with(&early, &o).is_ok());
    early[0] = 0xbf89_ffff;
    assert!(lower_with(&early, &o).is_err());
    for (offset, ok) in [(4, true), (16, false)] {
        let inv = Invocation {
            abi: abi(&[base as u32 + offset, 1, 0x7654_3210], base),
            mem: vec![0xdead_beef; 4],
            inputs: vec![],
            outputs: vec![],
        };
        let r = run_graphics(&code, &o, &inv);
        let mut want = inv.mem;
        if ok {
            want[1] = 0x7654_3210;
        }
        assert_eq!(r.mem, want);
        assert_eq!(
            r.abi[ABI_FAULT as usize],
            if ok { 0 } else { fault::OUTSIDE }
        );
    }
}

#[test]
fn compressed_mrt0_uses_two_packed_sources() {
    let mut o = Options::graphics(Stage::Pixel, 2, 0);
    let mut code = [0x7e000200, 0x7e020201, 0xf8001c0f, 0xffff0100, 0xbf810000];
    assert!(lower_with(&code, &o).is_err());
    o.color_format = 4;
    for (packed, expected) in [
        ([0xbc00_3c00, 0x8000_3800], [f(1.), f(-1.), f(0.5), f(-0.)]),
        (
            [0x0400_0001, 0xfc00_7bff],
            [0x3380_0000, 0x3880_0000, f(65504.), f(f32::NEG_INFINITY)],
        ),
        (
            [0x8001_0000, 0x7e00_7c00],
            [0, 0xb380_0000, f(f32::INFINITY), 0x7fc0_0000],
        ),
    ] {
        let inv = Invocation {
            abi: abi(&packed, 0),
            mem: vec![0; 4],
            inputs: vec![],
            outputs: vec![(out_loc(0), 4)],
        };
        assert_eq!(run_graphics(&code, &o, &inv).outputs[0], expected);
    }
    code[2] = 0xf8001c01;
    assert!(lower_with(&code, &o).is_err());
}

#[test]
fn only_bitwise_colour_exports_can_skip_float_controls() {
    let o = Options::graphics(Stage::Pixel, 1, 0);
    let export = exp(0, 0xf, true, true, [0; 4]);
    for (inst, preserve) in [(vop1(1, 0, 0), false), (vop1(6, 0, 0), true)] {
        let code = prog(&[inst, export.clone()]);
        let spv = lower_with(&code, &o).unwrap();
        spirv_val(&spv);
        assert_eq!(spv.windows(2).any(|w| w == [0x20011, 4464]), preserve);
    }
}

#[test]
fn separate_graphics_descriptor_sets() {
    for (stage, code, set) in [
        (Stage::Vertex, vertex_program(), 0),
        (Stage::Pixel, pixel_program(), 1),
    ] {
        let o = Options::graphics(stage, 3, 2);
        let spv = lower_with(&code, &o).unwrap();
        spirv_val(&spv);
        let mut words = &spv[5..];
        let mut sets = Vec::new();
        while !words.is_empty() {
            let (i, rest) = words.split_at((words[0] >> 16) as usize);
            if i[0] & 0xffff == 71 && i[2] == 34 {
                sets.push(i[3]);
            }
            words = rest;
        }
        assert_eq!(sets, [set, set]);
    }
}

/// Graphics form: one vertex per invocation; VertexIndex in v0,
/// InstanceIndex less the ABI's base instance in v3, user SGPRs from the
/// ABI buffer, guest memory from 0x1_0000 in the memory window; POS0 is
/// `Position` and parameter `n` output location `n`.
#[test]
fn vertex_graphics_form() {
    let base = 0x1_0000u32;
    let mut mem = vec![0u32; 0x400];
    put(
        &mut mem,
        0x40,
        &vsharp(base + 0x400, 16, 24, 77, [4, 5, 6, 7], 1),
    );
    for i in 0..24 {
        put(&mut mem, 0x400 + 16 * i, &attr(i));
    }
    let o = Options::graphics(Stage::Vertex, 2, 0);
    for index in [5u32, 23, 30] {
        let inv = Invocation {
            abi: abi(&[base + 0x40, 0], u64::from(base)),
            mem: mem.clone(),
            inputs: vec![(builtin(1, 42), vec![index]), (builtin(1, 43), vec![9])],
            outputs: vec![(builtin(3, 0), 4), (out_loc(0), 4), (out_loc(1), 4)],
        };
        let r = run_graphics(&vertex_program(), &o, &inv);
        let a = if index < 24 { attr(index) } else { [0; 4] };
        assert_eq!(r.outputs[0], a);
        assert_eq!(r.outputs[1], [f(index as f32), f(7.0), a[2], a[3]]);
        assert_eq!(r.outputs[2][..2], [a[0], f(index as f32)]);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
        assert_eq!(r.mem, mem);
    }
}

#[test]
fn projected_pixel_selects_its_own_interpolant() {
    let mut o = Options::graphics(Stage::Pixel, 4, 2);
    o.color_format = 9;
    o.float_mode = 0xc0;
    let words = [
        0xbefc0304, 0xc8080000, 0xc8090001, 0x7e0602f2, 0x7d840480, 0x02080702, 0xf800180f,
        0x04040404, 0xbf810000,
    ];
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let spv = Isa::Ps5.lower(&program, &o).unwrap();
    spirv_val(&spv);
    for (x, expected) in [(0., 1.), (0.25, 0.25)] {
        let inv = Invocation {
            abi: abi(&[0; 4], 0),
            mem: vec![0; 4],
            inputs: vec![
                (builtin(1, 5286), vec![f(1.), 0, 0]),
                (in_loc(0), vec![f(x); 12]),
                (in_loc(1), vec![0; 12]),
            ],
            outputs: vec![(out_loc(0), 4)],
        };
        let r = execute_module(&spv, &o, &inv, [0; 3], 0);
        assert_eq!(r.outputs[0], [f(expected); 4]);
    }
}

#[test]
fn ps5_pixel_fract_matches_dx_endpoint() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let code = prog(&[
        vop1(32, 4, v(0)),
        vop3(416, 5, [v(1), 0, 0]),
        vop1(1, 6, 0),
        vop1(32, 6, v(6)),
        exp(0, 15, true, true, [4, 5, 6, 0]),
    ]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    assert_eq!(p[0].name(), "V_FRACT_F32");
    assert_eq!(p[1].name(), "V_FRACT_F32");
    let cases = [
        (0x0000_0000, 0, 0),
        (0x8000_0000, 0, 0),
        (0x0000_0001, 0, 0x0000_0001),
        (0x007f_ffff, 0, 0x007f_ffff),
        (0x8000_0001, 0, 0x3f7f_ffff),
        (0x807f_ffff, 0, 0x3f7f_ffff),
        (0x0080_0000, 0x0080_0000, 0x0080_0000),
        (0x8080_0000, 0x3f7f_ffff, 0x3f7f_ffff),
        (0xb300_0000, 0x3f7f_ffff, 0x3f7f_ffff),
        (0xb300_0001, 0x3f7f_ffff, 0x3f7f_ffff),
        (0xb37f_ffff, 0x3f7f_ffff, 0x3f7f_ffff),
        (0xb380_0000, 0x3f7f_ffff, 0x3f7f_ffff),
        (0xb380_0001, 0x3f7f_ffff, 0x3f7f_ffff),
        (0xb380_0002, 0x3f7f_ffff, 0x3f7f_ffff),
        (0x3f7f_fffd, 0x3f7f_fffd, 0x3f7f_fffd),
        (0x3f7f_fffe, 0x3f7f_fffe, 0x3f7f_fffe),
        (0x3f7f_ffff, 0x3f7f_ffff, 0x3f7f_ffff),
        (0x3f80_0000, 0, 0),
        (0x3f80_0001, 0x3400_0000, 0x3400_0000),
        (0x4070_0000, 0x3f40_0000, 0x3f40_0000),
        (0xbf80_0000, 0, 0),
        (0xbf80_0001, 0x3f7f_fffe, 0x3f7f_fffe),
        (0xbfa0_0000, 0x3f40_0000, 0x3f40_0000),
        (0xbf7f_ffff, 0x3380_0000, 0x3380_0000),
        (0x7f80_0000, 0xffc0_0000, 0xffc0_0000),
        (0xff80_0000, 0xffc0_0000, 0xffc0_0000),
        (0x7fc1_2345, 0x7fc1_2345, 0x7fc1_2345),
        (0x7f81_2345, 0x7f81_2345, 0x7f81_2345),
        (0xffc2_3456, 0xffc2_3456, 0xffc2_3456),
        (0xff82_3456, 0xff82_3456, 0xff82_3456),
        (0x7f7f_ffff, 0, 0),
        (0xff7f_ffff, 0, 0),
    ];
    for (mode, keep) in [(0xc0, false), (0xf0, true)] {
        let mut o = Options::graphics(Stage::Pixel, 1, 0x300);
        o.float_mode = mode;
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        for (index, &(a, flush, preserve)) in cases.iter().enumerate() {
            let (b, b_flush, b_preserve) = cases[(index + 5) % cases.len()];
            let inv = Invocation {
                abi: abi(&[0xb300_0000], 0),
                mem: vec![0; 4],
                inputs: vec![(builtin(1, 15), vec![a, b, 0, ONE])],
                outputs: vec![(out_loc(0), 4)],
            };
            let result = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(
                result.outputs[0],
                [
                    if keep { preserve } else { flush },
                    if keep { b_preserve } else { b_flush },
                    0x3f7f_ffff,
                    a,
                ],
                "MODE={mode:02x}, input={a:08x}/{b:08x}"
            );
        }
        if let Some(dir) = std::env::var_os("RELIFT_FRACT_PIXEL_FIXTURE") {
            let file = std::path::PathBuf::from(dir).join(format!("fract-{mode:02x}.spv"));
            let bytes = spv
                .into_iter()
                .flat_map(u32::to_le_bytes)
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&file, &bytes).unwrap();
        }
    }
}

#[test]
fn ps5_pixel_fract_refuses_unproved_controls_by_name() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let lower = |inst, mode| {
        let mut o = Options::graphics(Stage::Pixel, 0, 0x300);
        o.float_mode = mode;
        let words = prog(&[inst, exp(0, 15, true, true, [4; 4])]);
        let p = Isa::Ps5.decode_all(&words).unwrap();
        assert_eq!(p[0].name(), "V_FRACT_F32");
        Isa::Ps5.lower(&p, &o)
    };
    let vop3 = |abs, neg, omod| vop3m(416, 4, [v(0), 0, 0], abs, neg, omod);
    let mut clamp = vop3(0, 0, 0);
    clamp[0] |= 1 << 15;
    let mut op_sel = vop3(0, 0, 0);
    op_sel[0] |= 1 << 11;
    for (inst, expected) in [
        (vop3(1, 0, 0), "ABS"),
        (vop3(0, 1, 0), "NEG"),
        (vop3(0, 0, 1), "OMOD"),
        (clamp, "CLAMP"),
        (op_sel, "OP_SEL"),
        (vec![vop1(32, 4, 249)[0], 0x0006_0600], "SDWA"),
        (vec![vop1(32, 4, 233)[0], 0xfac6_8800], "DPP"),
    ] {
        assert!(
            matches!(lower(inst, 0xc0), Err(LowerError::Unsupported(m)) if m.contains("V_FRACT_F32") && m.contains(expected)),
            "{expected}"
        );
    }
    for mode in [0xc1, 0xd0, 0xe0] {
        assert!(
            matches!(lower(vop1(32, 4, v(0)), mode), Err(LowerError::Unsupported(m)) if m.contains("V_FRACT_F32") && m.contains("MODE")),
            "{mode:02x}"
        );
    }
}

#[test]
fn pixel_center_position_pair() {
    let o = Options::graphics(Stage::Pixel, 0, 0x302);
    let code = prog(&[exp(0, 15, true, true, [0, 1, 2, 3])]);
    let inv = Invocation {
        abi: abi(&[], 0),
        mem: vec![0; 4],
        inputs: vec![
            (builtin(1, 5286), vec![f(0.5), f(0.125), f(0.375)]),
            (builtin(1, 15), vec![f(63.5), f(127.5), f(0.75), f(1.0)]),
        ],
        outputs: vec![(out_loc(0), 4)],
    };
    let r = run_graphics(&code, &o, &inv);
    assert_eq!(r.outputs[0], [f(0.125), f(0.375), f(63.5), f(127.5)]);
    for (addr, name) in [(0x702, "POS_Z_FLOAT_ENA"), (0xb02, "POS_W_FLOAT_ENA")] {
        let o = Options::graphics(Stage::Pixel, 0, addr);
        assert!(matches!(lower_with(&code,&o),Err(LowerError::Unsupported(m)) if m.contains(name)));
    }
    for mask in 1u32..4 {
        let o = Options::graphics(Stage::Pixel, 0, 2 | (mask << 8));
        let mut slot = 2;
        let mut regs = [0; 4];
        let mut expected = [f(0.125); 4];
        for component in 0..4 {
            if mask & (1 << component) != 0 {
                regs[component] = slot;
                expected[component] = inv.inputs[1].1[component];
                slot += 1;
            }
        }
        let code = prog(&[exp(0, 15, true, true, regs)]);
        assert_eq!(run_graphics(&code, &o, &inv).outputs[0], expected);
    }
}

#[test]
fn sdwa_center_and_user_reuse_preserve_the_selected_path() {
    use relift_gpu_amdgpu::lower::lower_pixel_sdwa;

    let words = [
        0xbefc_0302,
        0xc800_0000,
        0xc801_0001,
        0xbf06_8001,
        0xbf85_0001,
        0xbe80_03f2,
        0x1002_00f9,
        0x0686_2600,
        0x5e00_0300,
        0xf800_1c0f,
        0,
        0xbf81_0000,
    ];
    let mut o = Options::graphics(Stage::Pixel, 2, 2);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.color_format = 4;
    o.wave64 = true;
    o.dx10_clamp = Some(true);
    let spv = lower_pixel_sdwa(&words, &o).expect("SDWA input reuse");
    spirv_val(&spv);
    for (guard, product) in [(0, 0.21875), (1, 0.4375)] {
        let inv = Invocation {
            abi: abi(&[f(0.5), guard], 0),
            mem: vec![0; 4],
            inputs: vec![
                (builtin(1, 5286), vec![f(0.25), f(0.25), f(0.5)]),
                (
                    in_loc(0),
                    [0.125, 0.875, 0.375]
                        .into_iter()
                        .flat_map(|x| [f(x), 0, 0, 0])
                        .collect(),
                ),
            ],
            outputs: vec![(out_loc(0), 4)],
        };
        let out = execute_module(&spv, &o, &inv, [0; 3], 0);
        assert_eq!(
            out.outputs[0],
            [f(0.4375), f(product), f(0.4375), f(product)]
        );
    }
    for (at, extra) in [
        (3, vec![0xc808_0100, 0xc809_0101]),
        (1, vec![0xbf06_8001, 0xbf85_0001, 0x7e00_02f2]),
    ] {
        let mut changed = words.to_vec();
        changed.splice(at..at, extra);
        let err = lower_pixel_sdwa(&changed, &o).unwrap_err().to_string();
        assert!(err.contains("requires full center PARAM0"), "{err}");
    }
}

/// Graphics form: PERSP_CENTER's I and J are `BaryCoordKHR`'s y and z
/// in v0 and v1; attribute `a` is the `PerVertexKHR` input at location
/// `a`, with P10 = P1 - P0 and P20 = P2 - P0; MRT0 is output location 0.
#[test]
fn pixel_graphics_form() {
    let o = Options::graphics(Stage::Pixel, 3, 2);
    let verts: Vec<[f32; 4]> = vec![
        [0.5, -2.0, 7.25, 1.0],
        [1.5, 3.0, -0.5, 2.0],
        [4.0, 0.0, 1.0, 8.0],
    ];
    let verts1: Vec<[f32; 4]> = vec![
        [9.0, 8.0, 7.0, 6.0],
        [1.0, 2.5, 3.0, 4.0],
        [0.0, 0.0, 0.0, 0.0],
    ];
    let flat = |v: &Vec<[f32; 4]>| v.iter().flatten().map(|x| x.to_bits()).collect::<Vec<_>>();
    let (i, j) = (0.3f32, 0.45f32);
    let inv = Invocation {
        abi: abi(&[1, 2, 0x2_0000], 0),
        mem: vec![0; 4],
        inputs: vec![
            (builtin(1, 5286), vec![f(1.0 - i - j), f(i), f(j)]),
            (in_loc(0), flat(&verts)),
            (in_loc(1), flat(&verts1)),
        ],
        outputs: vec![(out_loc(0), 4)],
    };
    let r = run_graphics(&pixel_program(), &o, &inv);
    let p = |v: &Vec<[f32; 4]>, c: usize| {
        [
            v[0][c].to_bits(),
            (v[1][c] - v[0][c]).to_bits(),
            (v[2][c] - v[0][c]).to_bits(),
        ]
    };
    assert_eq!(
        r.outputs[0],
        [
            interp(p(&verts, 0), f(i), f(j)),
            interp(p(&verts, 1), f(i), f(j)),
            p(&verts1, 3)[0],
            p(&verts1, 2)[1],
        ]
    );
}

/// Graphics-form refusals: inputs the pixel form cannot give, targets a
/// stage has no output for, and lane access across invocations.
#[test]
fn graphics_form_refusals() {
    let px = Options::graphics(Stage::Pixel, 0, 1 << 13);
    match lower_with(&pixel_program(), &px) {
        Err(LowerError::Unsupported(m)) => assert!(m.contains("ANCILLARY"), "{m}"),
        Ok(_) => panic!("ANCILLARY lowered"),
    }
    let vs = Options::graphics(Stage::Vertex, 0, 0);
    for (code, why) in [
        (prog(&[exp(0, 0xf, true, true, [0; 4])]), "EXP"),
        (prog(&[exp(13, 0xf, true, false, [0; 4])]), "EXP"),
        (prog(&[vop3(0x360, 1, [v(0), int(1), 0])]), "V_READLANE_B32"),
    ] {
        match lower_with(&code, &vs) {
            Err(LowerError::Unsupported(m)) => assert!(m.starts_with(why), "{m}"),
            Ok(_) => panic!("{why} lowered"),
        }
    }
    let cs = Options::compute_one(0);
    let cross_lane = prog(&[vop3(0x360, 1, [v(0), int(1), 0])]);
    assert!(lower_with(&cross_lane, &cs).is_err());
    for op in [
        sop1(3, EXEC_LO, int(3)),
        vop1(1, 4, EXEC_LO),
        vop1(1, 4, 0),
        global(28, 0, 0, 4, 0, 0),
    ] {
        assert!(lower_with(&prog(&[op]), &cs).is_err());
    }
    assert!(lower_with(&prog(&[vop1(1, 126, int(1))]), &cs).is_ok());
    assert!(lower_with(&[], &cs).is_err());
}
