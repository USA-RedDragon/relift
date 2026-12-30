use super::common::*;
use relift_gpu_amdgpu::lower::{ABI_BINDING, ABI_FAULT, MEMORY_BINDING, Options};
use relift_gpu_spvi::{Memory, group::run_workgroup};

#[test]
fn scalar_traps_stop_the_wave_even_without_active_lanes() {
    let o = Options::compute_wave(2, [32, 1, 1], 0, 0);
    let fault = 0x10000 + 4 * u64::from(ABI_FAULT);
    for (mask, id) in [(0, 0), (1, 0xff), (3, 0x1234)] {
        let p = prog(&[
            sop1(3, EXEC_LO, int(mask)),
            sopp(18, id),
            global(28, 0, 0, 0, 0, 0),
        ]);
        let mut done = run(&p, &o);
        assert_eq!(done.mem.read(fault, 4), 64 | ((id as u64 & 255) << 8));
        assert_eq!(done.mem.read(0x100000, 4), u64::from(u32::MAX));
    }
    let p = prog(&[
        sopp(9, 1),
        sopp(18, 3),
        vop2(26, 1, int(2), 0),
        global(28, 0, 1, 0, 0, 0),
    ]);
    let mut done = run(&p, &o);
    assert_eq!(done.mem.read(fault, 4), 0);
    assert_eq!(done.mem.read(0x100000, 4), 0);
}
#[test]
fn two_trapping_waves_do_not_merge_ids() {
    let o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    let p = prog(&[
        vop1(2, 10, v(0)),
        sopc(6, 10, int(0)),
        sopp(5, 1),
        sopp(18, 1),
        sopp(18, 2),
    ]);
    let mut done = run(&p, &o);
    let fault = done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4);
    assert!(matches!(fault, 0x140 | 0x240), "{fault:#x}");
    let p = prog(&[sopp(9, 1), sopp(18, 42), sopp(10, 0)]);
    assert!(
        lower_with(&p, &o)
            .unwrap_err()
            .to_string()
            .contains("S_BARRIER")
    );
}
#[test]
fn divergent_waves_rejoin_before_exchanging_lds() {
    let p = prog(&[
        vop1(1, 4, int(9)),
        vop1(2, 10, v(0)),
        sopc(6, 10, int(0)),
        sopp(4, 1),
        vop1(1, 4, int(7)),
        vop2(26, 1, int(2), 0),
        vec![0xd8340000, 0x00000401],
        sopp(10, 0),
        vec![vop2(29, 2, 255, 1)[0], 128],
        vec![0xd8d80000, 0x03000002],
        global(28, 0, 1, 3, 0, 0),
    ]);
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let mut done = run(&p, &o);
    for lane in 0..64u64 {
        assert_eq!(
            done.mem.read(0x100000 + 4 * lane, 4),
            if lane < 32 { 9 } else { 7 }
        );
    }
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    for code in [
        prog(&[sopp(5, 1), sopp(1, 0), sopp(10, 0)]),
        prog(&[sopp(5, -1), sopp(10, 0)]),
        prog(&[sopp(5, 1), sopp(10, 0), sopp(10, 0)]),
        prog(&[sopp(10, 0), sopp(5, -2)]),
    ] {
        assert!(
            lower_with(&code, &o)
                .unwrap_err()
                .to_string()
                .contains("S_BARRIER")
        );
    }
}

#[test]
fn ps5_wave64_barriers_publish_between_waves_before_retirement() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [128, 1, 1], 0, 0);
    o.wave64 = true;
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let lower = |w: &[u32]| Isa::Ps5.lower(&Isa::Ps5.decode_all(w).unwrap(), &o);
    for retire in [false, true] {
        let mut code = vec![
            vop2(26, 1, int(2), 0),
            vec![0xd8340000, 1],
            sopp(12, 0),
            sopp(10, 0),
        ];
        if retire {
            code.extend([vop1(2, 8, v(0)), sopc(6, 8, int(0)), sopp(5, 1), sopp(1, 0)]);
        }
        code.extend([
            vec![vop2(29, 3, 255, 1)[0], 256],
            vec![0xd8d80000, 0x04000003],
            sopp(12, 0),
            sopp(10, 0),
            global(28, 0, 1, 4, 0, 0),
            sopp(12, 0),
        ]);
        let mut done = run_spv(&lower(&prog(&code)).unwrap(), &o);
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
        for l in 0..128u64 {
            assert_eq!(
                done.mem.read(0x100000 + 4 * l, 4),
                if retire && l >= 64 {
                    u64::from(u32::MAX)
                } else {
                    l ^ 64
                }
            );
        }
    }
    for code in [
        prog(&[sopp(8, 1), sopp(10, 0), sopp(10, 0)]),
        prog(&[sopp(10, 0), sopp(5, -2)]),
    ] {
        assert!(lower(&code).unwrap_err().to_string().contains("S_BARRIER"));
    }
}

#[test]
fn ps5_waves_can_retire_between_static_rendezvous() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let lower = |words: &[u32]| Isa::Ps5.lower(&Isa::Ps5.decode_all(words).unwrap(), &o);
    let words = [
        0x34020082, 0x7e080300, 0x4e080881, 0x7d220880, 0xbf89fffd, 0xbefe03c1, 0xd8340000, 0x1,
        0xbf8a0000, 0x7da800a0, 0xbf880007, 0x3a0602ff, 0x80, 0xd8d80000, 0x5000003, 0xbf8a0000,
        0xdc708000, 0x501, 0xbf810000,
    ];
    let status = 0x10000 + 4 * u64::from(ABI_FAULT);
    let mut done = run_spv(&lower(&words).unwrap(), &o);
    assert_eq!(done.mem.read(status, 4), 0);
    for lane in 0..64u64 {
        assert_eq!(
            done.mem.read(0x100000 + 4 * lane, 4),
            if lane < 32 {
                lane ^ 32
            } else {
                u64::from(u32::MAX)
            }
        );
    }
    let mut trap = words.to_vec();
    trap[10] = 0xbf880008;
    trap.push(0xbf92002a);
    let mut done = run_spv(&lower(&trap).unwrap(), &o);
    assert_eq!(done.mem.read(status, 4), 0x2a40);
    for code in [
        prog(&[sopp(8, 1), sopp(10, 0), sopp(10, 0)]),
        prog(&[sopp(10, 0), sopp(5, -2)]),
    ] {
        assert!(lower(&code).unwrap_err().to_string().contains("S_BARRIER"));
    }
}

#[test]
fn ngg_publication_two_wave_payload_witness() {
    use relift_gpu_amdgpu::{Decode, Isa, cfg::Graph, lower::Lower, lower::analyze_ngg_paths};
    let exchange = [
        0x34020082, 0xd8340000, 1, 0xbf8cc07f, 0xbf8a0000, 0x3a0402ff, 128, 0xd8d80000, 0x03000002,
        0xbf8cc07f,
    ];
    let mut geometry = exchange.to_vec();
    geometry.extend([
        0xbf900009, 0xf8000941, 0, 0xf80008cf, 0x03030303, 0xbf810000,
    ]);
    let graph = Graph::decode(Isa::Ps5, &geometry).unwrap();
    assert_eq!(analyze_ngg_paths(&graph, 2), "NGG LDS payload unproved");
    let mut compute = exchange.to_vec();
    compute.extend(global(28, 0, 1, 3, 0, 0));
    compute.push(0xbf810000);
    let mut options = Options::compute_wave(2, [64, 1, 1], 0, 0);
    options.workgroup.as_mut().unwrap().lds_blocks = 1;
    let program = Isa::Ps5.decode_all(&compute).unwrap();
    let mut done = run_spv(&Isa::Ps5.lower(&program, &options).unwrap(), &options);
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    for lane in 0..64u64 {
        assert_eq!(done.mem.read(0x100000 + 4 * lane, 4), lane ^ 32);
    }
}

#[test]
fn lds_shares_values_between_two_guest_waves() {
    let p = prog(&[
        vop2(26, 1, int(2), 0),
        vec![0xd8340000, 0x00000001],
        sopp(10, 0),
        vec![vop2(29, 2, 255, 1)[0], 128],
        vec![0xd8d80000, 0x03000002],
        global(28, 0, 1, 3, 0, 0),
    ]);
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    assert!(lower_with(&p, &o).is_err());
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let spv = lower_with(&p, &o).unwrap();
    let mut words = &spv[5..];
    let mut constants = std::collections::BTreeMap::new();
    let mut barriers = Vec::new();
    while !words.is_empty() {
        let (inst, rest) = words.split_at((words[0] >> 16) as usize);
        match inst[0] as u16 {
            43 if inst.len() == 4 => {
                constants.insert(inst[2], inst[3]);
            }
            224 => barriers.push([
                constants[&inst[1]],
                constants[&inst[2]],
                constants[&inst[3]],
            ]),
            _ => {}
        }
        words = rest;
    }
    assert_eq!(barriers, [[2, 2, 0x148]]);
    let mut done = run(&p, &o);
    for k in 0..64u64 {
        assert_eq!(done.mem.read(0x100000 + 4 * k, 4), k ^ 32);
    }
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
}
fn run(p: &[u32], o: &Options) -> relift_gpu_spvi::group::Done {
    run_spv(&lower_with(p, o).unwrap(), o)
}
fn run_spv(spv: &[u32], o: &Options) -> relift_gpu_spvi::group::Done {
    spirv_val(spv);
    let mut env = env();
    env.uniforms.insert((0, ABI_BINDING), 0x10000);
    env.uniforms.insert((0, MEMORY_BINDING), 0x100000);
    let mem = Memory {
        regions: vec![(0x10000, vec![0; 512]), (0x100000, vec![255; 1024])],
    };
    run_workgroup(
        spv,
        &env,
        &Memory { regions: vec![] },
        mem,
        [
            o.workgroup.unwrap().threads[0].div_ceil(if o.wave64 { 64 } else { 32 }),
            1,
            1,
        ],
        1,
        1000000,
    )
    .unwrap()
}
#[test]
fn ngg_entry_exec_partial_wave_reference() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    for width in [32, 64] {
        let mut o = Options::compute_wave(2, [width, 1, 1], 0, 0);
        o.wave64 = width == 64;
        for full in [true, false] {
            let p = prog(&[
                vop2(26, 1, int(2), 0),
                vop1(1, 7, int(13)),
                sop1(4, EXEC_LO, int(7)),
                if full {
                    sop1(4, EXEC_LO, int(-1))
                } else {
                    sopp(0, 0)
                },
                sop1(4, 24, EXEC_LO),
                vop1(1, 7, 24),
                sop1(4, EXEC_LO, int(-1)),
                vop1(5, 10, v(7)),
                global(28, 0, 1, 10, 0, 0),
                sopp(12, 0),
            ]);
            let spv = Isa::Ps5
                .lower(&Isa::Ps5.decode_all(&p).unwrap(), &o)
                .unwrap();
            let mut done = run_spv(&spv, &o);
            assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
            for lane in 0..u64::from(width) {
                let value = if full {
                    -1.0_f32
                } else if lane < 3 {
                    7.0
                } else {
                    13.0
                };
                assert_eq!(
                    done.mem.read(0x100000 + 4 * lane, 4),
                    u64::from(value.to_bits())
                );
            }
        }
    }
}

#[test]
fn ps5_wave64_lds_atomics_respect_exec_and_return_pre_op_values() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.workgroup.as_mut().unwrap().lds_blocks = 2;
    for (op, initial, data, want) in [
        (0xd8480000, 0x40000000u32, 0x3f800000, 0x3f800020u32),
        (0xd84c0000, 0, 0x3f800000, 0x3f80003f),
        (0xd8200000, 0, 0x80000000, 0x8000003f),
        (0xd8240000, u32::MAX, 0x80000000, 0x80000020),
        (0xd8000000, 0, 0, 1520),
    ] {
        let p = prog(&[
            vop1(1, 1, int(0)),
            vec![vop2(29, 2, 255, 0)[0], data],
            vec![vop1(1, 3, 255)[0], initial],
            vop1(1, 5, int(1)),
            sop1(4, EXEC_LO, int(1)),
            vec![0xd8340000, 0x301],
            sopp(12, 0),
            sop1(3, EXEC_LO, int(0)),
            sop1(3, EXEC_HI, int(-1)),
            vec![op, 0x201],
            sopp(12, 0),
            sop1(4, EXEC_LO, int(-1)),
            vec![0xd8d80000, 0x04000001],
            sopp(12, 0),
            vop2(26, 6, int(2), 0),
            global(28, 0, 6, 4, 0, 0),
            vec![0xd8800000, 0x07000501],
            sopp(12, 0),
            global(28, 0, 6, 7, 0, 256),
            sopp(12, 0),
        ]);
        let p = Isa::Ps5.decode_all(&p).unwrap();
        let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
        let mut old = Vec::new();
        for l in 0..64u64 {
            assert_eq!(done.mem.read(0x100000 + 4 * l, 4), u64::from(want));
            old.push(done.mem.read(0x100100 + 4 * l, 4) as u32);
        }
        old.sort_unstable();
        assert_eq!(old, (want..want + 64).collect::<Vec<_>>());
    }
}

#[test]
fn ps5_wave64_lds_padding_is_distinct_from_out_of_range() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    for (addr, value, fault) in [
        (508, 42, 0),
        (512, 0, 128),
        (1020, 0, 128),
        (1024, 0, 0),
        (65532, 0, 0),
    ] {
        let p = prog(&[
            sop1(3, EXEC_LO, int(0)),
            sop1(3, EXEC_HI, int(1)),
            vop1(1, 1, int(0)),
            vop1(1, 2, int(42)),
            vop1(1, 3, int(17)),
            vec![0xd8340000 | addr, 0x201],
            sopp(12, 0),
            vec![0xd8d80000 | addr, 0x03000001],
            sopp(12, 0),
            global(28, 0, 1, 3, 0, 0),
            sopp(12, 0),
        ]);
        let p = Isa::Ps5.decode_all(&p).unwrap();
        let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), fault);
        assert_eq!(done.mem.read(0x100000, 4), value);
    }
}

#[test]
fn ps5_wave64_lds_both_halves_share_one_allocation() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.workgroup.as_mut().unwrap().lds_blocks = 2;
    for (write, read, shift, count) in [
        (0xd8340000, 0xd8d80000, 2, 1),
        (0xd9340000, 0xd9d80000, 3, 2),
        (0xdb780000, 0xdbf80000, 4, 3),
        (0xdb7c0000, 0xdbfc0000, 4, 4),
        (0xd8384000, 0xd8dc4000, 2, 2),
        (0xd9384000, 0xd9dc4000, 3, 4),
        (0xd83c0100, 0xd8e00100, 2, 2),
        (0xd93c0100, 0xd9e00100, 3, 4),
    ] {
        let mut code = vec![
            vop2(26, 1, int(shift), 0),
            vop2(26, 2, int(2), 0),
            vop1(1, 4, v(0)),
            vop1(1, 5, int(9)),
            vop1(1, 6, int(11)),
            vop1(1, 7, int(13)),
            vec![write, 0x00060401],
            sopp(12, 0),
            vec![vop2(29, 3, 255, 1)[0], 32 << shift],
            vec![read, 0x03000003],
            sopp(12, 0),
        ];
        for j in 0..count {
            code.push(global(28, 0, 2, 3 + j, 0, 256 * j as i32));
        }
        let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
        let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
        for l in 0..64u64 {
            let want = [l ^ 32, if shift == 2 { 11 } else { 9 }, 11, 13];
            for j in 0..4 {
                assert_eq!(
                    done.mem.read(0x100000 + 4 * l + 256 * j, 4),
                    if j < u64::from(count) {
                        want[j as usize]
                    } else {
                        u64::from(u32::MAX)
                    }
                );
            }
        }
    }
}

#[test]
fn three_dwords_cross_waves_without_touching_a_fourth() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 2;
    let p = Isa::Ps5
        .decode_all(&[
            0x34020084, 0x7e040287, 0x7e060300, 0x7e080289, 0xdb780004, 0x201, 0xbf8a0000,
            0x3a0a02ff, 0x200, 0xdbf80004, 0x5000005, 0xdc708000, 0x501, 0xdc708004, 0x601,
            0xdc708008, 0x701, 0xbf810000,
        ])
        .unwrap();
    let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
    for lane in 0..64u64 {
        let base = 0x100000 + 16 * lane;
        assert_eq!(done.mem.read(base, 4), 7);
        assert_eq!(done.mem.read(base + 4, 4), lane ^ 32);
        assert_eq!(done.mem.read(base + 8, 4), 9);
        assert_eq!(done.mem.read(base + 12, 4), u64::from(u32::MAX));
    }
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    for words in [[0xdb780000, 0xfe00], [0xdbf80000, 0xfe000000]] {
        let p = Isa::Ps5.decode_all(&prog(&[words.to_vec()])).unwrap();
        assert!(
            Isa::Ps5
                .lower(&p, &o)
                .unwrap_err()
                .to_string()
                .contains("VGPR range")
        );
    }
}

#[test]
fn ps5_wave64_addtid_counts_all_lanes_and_restarts_at_the_next_wave() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [128, 1, 1], 0, 0);
    o.wave64 = true;
    o.workgroup.as_mut().unwrap().lds_blocks = 2;
    let p = Isa::Ps5
        .decode_all(&[
            0x7e140500, 0x8f7c820a, 0x887cf47c, 0xdac00200, 0, 0xbf8a0000, 0x897cff7c, 256,
            0xdac40200, 0x03000000, 0x34020082, 0xdc708000, 0x301, 0xbf810000,
        ])
        .unwrap();
    let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
    for lane in 0..128u64 {
        assert_eq!(done.mem.read(0x100000 + 4 * lane, 4), lane ^ 64);
    }
    let fault = 0x10000 + 4 * u64::from(ABI_FAULT);
    assert_eq!(done.mem.read(fault, 4), 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
    assert_eq!(
        done.mem.read(fault, 4),
        u64::from(relift_gpu_amdgpu::lower::fault::LDS_PADDING)
    );
}

#[test]
fn addtid_uses_low_m0_and_wave_local_lane() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let p = Isa::Ps5
        .decode_all(&[
            0x7e140500, 0x8f7c820a, 0x887cf47c, 0xdac00100, 0x0, 0xbf8a0000, 0x897cff7c, 0x80,
            0xdac40100, 0x3000000, 0x34020082, 0xdc708000, 0x301, 0xbf810000,
        ])
        .unwrap();
    let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
    for lane in 0..64u64 {
        assert_eq!(done.mem.read(0x100000 + 4 * lane, 4), lane ^ 32);
    }
    let fault = 0x10000 + 4 * u64::from(ABI_FAULT);
    assert_eq!(done.mem.read(fault, 4), 0);
    for (base, offset, why) in [
        (1, 3, relift_gpu_amdgpu::lower::fault::MISALIGNED),
        (0, 512, relift_gpu_amdgpu::lower::fault::OUTSIDE),
    ] {
        let code = prog(&[
            sop1(3, M0, int(base)),
            vec![0xdac40000 | offset, 0x03000000],
        ]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
        assert_eq!(done.mem.read(fault, 4), u64::from(why));
    }
}

#[test]
fn integer_extrema_and_bits_are_atomic_across_waves() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    for (opcode, initial, expected) in [
        (5, 0, 0x80000000u64),
        (6, 0, 0),
        (7, 0, 0),
        (8, 0, 0x8000003f),
        (9, -1, 0x80000000),
        (10, 0, 0x8000003f),
    ] {
        let op = 0xd8000000 | (opcode << 18);
        let p = prog(&[
            vop1(1, 1, int(0)),
            vec![vop2(29, 2, 255, 0)[0], 0x80000000],
            vop1(1, 3, int(initial)),
            vopc(210, int(0), 0),
            vec![0xd83401fc, 0x00000301],
            sop1(3, EXEC_LO, int(-1)),
            sopp(10, 0),
            vec![op | 508, 0x00000201],
            sopp(10, 0),
            vec![op | 0x800000 | 508, 0x03000201],
            vop2(26, 4, int(2), 0),
            global(28, 0, 4, 3, 0, 0),
        ]);
        let p = Isa::Ps5.decode_all(&p).unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        let mut done = run_spv(&spv, &o);
        for lane in 0..64u64 {
            assert_eq!(done.mem.read(0x100000 + 4 * lane, 4), expected);
        }
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    }
}

#[test]
fn lds_float_extrema_contend_on_one_word_across_waves() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    for (op, rtn, expected) in [
        (0xd8480000, 0xd8c80000, 0x3f800000),
        (0xd84c0000, 0xd8cc0000, 0x3f80003f),
    ] {
        let p = prog(&[
            vop1(1, 1, int(0)),
            vec![vop2(29, 2, 255, 0)[0], 0x3f800000],
            vop1(1, 3, int(-1)),
            vopc(210, int(0), 0),
            vec![0xd8340000, 0x00000301],
            sop1(3, EXEC_LO, int(-1)),
            sopp(10, 0),
            vec![op, 0x00000201],
            sopp(10, 0),
            vec![rtn, 0x03000201],
            vop2(26, 4, int(2), 0),
            global(28, 0, 4, 3, 0, 0),
        ]);
        let p = Isa::Ps5.decode_all(&p).unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        let mut done = run_spv(&spv, &o);
        for lane in 0..64u64 {
            assert_eq!(done.mem.read(0x100000 + 4 * lane, 4), expected);
        }
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    }
}

#[test]
fn two_waves_atomically_increment_one_lds_word() {
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let p = prog(&[
        vop1(1, 1, int(0)),
        vop1(1, 2, int(-1)),
        vop1(1, 3, int(1)),
        vopc(210, int(0), 0),
        vec![0xd83401fc, 0x00000201],
        sop1(3, EXEC_LO, int(-1)),
        sopp(10, 0),
        vec![0xd80001fc, 0x00000301],
        sopp(10, 0),
        vec![0xd88001fc, 0x03000301],
        vop2(26, 4, int(2), 0),
        global(28, 0, 4, 3, 0, 0),
    ]);
    let mut done = run(&p, &o);
    let mut prior: Vec<_> = (0..64u64)
        .map(|j| done.mem.read(0x100000 + 4 * j, 4))
        .collect();
    prior.sort_unstable();
    assert_eq!(prior, (63..127).collect::<Vec<_>>());
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
}
#[test]
fn ps5_wave64_bpermute_stays_inside_each_half() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    let lower = |w: &[u32]| Isa::Ps5.lower(&Isa::Ps5.decode_all(w).unwrap(), &o);
    let p = prog(&[
        vop2(26, 1, int(2), 0),
        vec![vop2(29, 2, 255, 0)[0], 128],
        sop1(3, EXEC_LO, int(-2)),
        sop1(3, EXEC_LO + 1, int(-3)),
        vec![0xdacc007f, 0x02000201],
        sop1(3, EXEC_LO, int(-1)),
        sop1(3, EXEC_LO + 1, int(-1)),
        global(28, 0, 1, 2, 0, 0),
    ]);
    let mut done = run_spv(&lower(&p).unwrap(), &o);
    for l in 0..64u64 {
        let expected = match l {
            0 | 33 => l + 128,
            1 | 34 => 0,
            32 => 191,
            _ => l + 127,
        };
        assert_eq!(done.mem.read(0x100000 + 4 * l, 4), expected, "lane {l}");
    }
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    assert!(lower(&prog(&[vec![0xdace0000, 0x02000201]])).is_err());
}
#[test]
fn bpermute_wraps_and_stages_each_wave_without_lds() {
    let o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    let p = prog(&[
        vop2(26, 1, int(2), 0),
        vec![vop2(29, 2, 255, 0)[0], 128],
        sop1(3, EXEC_LO, int(-2)),
        vec![0xdacc007f, 0x02000201],
        sop1(3, EXEC_LO, int(-1)),
        global(28, 0, 1, 2, 0, 0),
    ]);
    let mut done = run(&p, &o);
    for l in 0..64u64 {
        let expected = match l % 32 {
            0 => l + 128,
            1 => 0,
            _ => l + 127,
        };
        assert_eq!(done.mem.read(0x100000 + 4 * l, 4), expected, "lane {l}");
    }
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    assert!(lower_with(&prog(&[vec![0xdace0000, 0x02000201]]), &o).is_err());
}
#[test]
fn ps5_st64_pairs_use_offsets_in_units_of_256_bytes() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{Lower, fault},
    };
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 2;
    let words = [
        0x34020082, 0x7e04028b, 0xd83c0301, 0x20001, 0xbf8a0000, 0x3a0602ff, 0x80, 0xd8dc40c0,
        0x4000003, 0xd8e00103, 0x6000003, 0xdc708000, 0x401, 0xdc708100, 0x501, 0xdc708200, 0x601,
        0xdc708300, 0x701, 0xbf810000,
    ];
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let mut done = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
    let status = 0x10000 + 4 * u64::from(ABI_FAULT);
    assert_eq!(done.mem.read(status, 4), 0);
    for lane in 0..64u64 {
        for (j, val) in [11, lane ^ 32, 11, lane ^ 32].into_iter().enumerate() {
            assert_eq!(done.mem.read(0x100000 + 4 * lane + 256 * j as u64, 4), val);
        }
    }
    assert!(lower_with(&words, &o).is_err());
    for pair in [
        [0xd83c0101, 0x201],
        [0xd8e00100, 0xff000000],
        [0xd83e0100, 0],
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[pair.to_vec()])).unwrap();
        assert!(Isa::Ps5.lower(&p, &o).is_err());
    }
    for op in [0xd83c0400, 0xd8e00004] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vop2(26, 1, int(2), 0), vec![op, 1]]))
            .unwrap();
        let mut d = run_spv(&Isa::Ps5.lower(&p, &o).unwrap(), &o);
        assert_eq!(d.mem.read(status, 4), u64::from(fault::OUTSIDE));
    }
}

#[test]
fn paired_qwords_use_eight_byte_offsets_and_distinct_register_pairs() {
    let mut o = Options::compute_wave(2, [1, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let mut code = vec![
        vop1(1, 4, int(11)),
        vop1(1, 5, int(12)),
        vop1(1, 6, int(13)),
        vop1(1, 7, int(14)),
        vec![0xd9383f04, 0x00060400],
        vec![0xd9dc043f, 0x08000000],
        vec![0xd9d80020, 0x0c000000],
        vec![0xd9d801f8, 0x0e000000],
    ];
    for j in 0..8 {
        code.push(global(28, 0, 0, 8 + j, 0, 4 * j as i32));
    }
    let mut done = run(&prog(&code), &o);
    for (j, v) in [13, 14, 11, 12, 11, 12, 13, 14].into_iter().enumerate() {
        assert_eq!(done.mem.read(0x100000 + 4 * j as u64, 4), v);
    }
    assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    for words in [
        [0xd9380100, 0x00ff0400],
        [0xd9380100, 0x0006ff00],
        [0xd9dc0100, 0xfd000000],
        [0xd9dc0101, 0x08000000],
        [0xd9380101, 0x00060400],
    ] {
        assert!(lower_with(&prog(&[words.to_vec()]), &o).is_err());
    }
    let mut misaligned = run(
        &prog(&[vop1(1, 1, int(4)), vec![0xd9dc0100, 0x08000001]]),
        &o,
    );
    assert_eq!(
        misaligned.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4),
        u64::from(relift_gpu_amdgpu::lower::fault::MISALIGNED)
    );
    for op in [0xd9384001, 0xd9dc0140] {
        let mut done = run(&prog(&[vec![op, 0]]), &o);
        assert_eq!(
            done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4),
            u64::from(relift_gpu_amdgpu::lower::fault::OUTSIDE)
        );
    }
}
#[test]
fn lds_widths_offsets_and_faults() {
    let mut o = Options::compute_wave(2, [1, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    for (write, read, n) in [
        (0xd9340010, 0xd9d80010, 2),
        (0xdb7c0010, 0xdbfc0010, 4),
        (0xd8380804, 0xd8dc0804, 2),
    ] {
        let mut code = vec![
            vop1(1, 4, int(11)),
            vop1(1, 5, int(12)),
            vop1(1, 6, int(13)),
            vop1(1, 7, int(14)),
            vec![write, 0x00050400],
            vec![read, 0x08000000],
        ];
        for j in 0..n {
            code.push(global(28, 0, 0, 8 + j, 0, 4 * j as i32));
        }
        let mut done = run(&prog(&code), &o);
        for j in 0..u64::from(n) {
            assert_eq!(done.mem.read(0x100000 + j * 4, 4), 11 + j);
        }
    }
    for (op, fault) in [
        (0xd8800200, relift_gpu_amdgpu::lower::fault::OUTSIDE),
        (0xd8000001, relift_gpu_amdgpu::lower::fault::MISALIGNED),
        (0xd8340200, relift_gpu_amdgpu::lower::fault::OUTSIDE),
        (0xd8340001, relift_gpu_amdgpu::lower::fault::MISALIGNED),
    ] {
        let mut done = run(&prog(&[vec![op, 0]]), &o);
        assert_eq!(
            done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4),
            u64::from(fault)
        );
    }
    assert!(lower_with(&prog(&[vec![0xd8360000, 0]]), &o).is_err());
    o.workgroup.as_mut().unwrap().threads = [64, 1, 1];
    assert!(lower_with(&prog(&[sopp(5, 1), sopp(10, 0)]), &o).is_err());
}
#[test]
fn ps5_lds_float_extrema_follow_input_denorm_mode() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut o = Options::compute_wave(2, [1, 1, 1], 0, 0);
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    for mode in [0xc0, 0xf0, 0xd0, 0xe0] {
        o.float_mode = mode;
        for (op, sign) in [(0xd8480000, 0x80000000u32), (0xd84c0000, 0)] {
            let p = prog(&[
                vop1(1, 1, int(1)),
                vec![vop1(1, 2, 255)[0], 0x80000001],
                vec![0xd8340000, 0x100],
                sopp(12, 0),
                vec![op | 0x00800000, 0x03000200],
                sopp(12, 0),
                vec![0xd8d80000, 0x04000000],
                sopp(12, 0),
                global(29, 0, 0, 3, 0, 0),
            ]);
            let p = Isa::Ps5.decode_all(&p).unwrap();
            let spv = Isa::Ps5.lower(&p, &o).unwrap();
            let mut done = run_spv(&spv, &o);
            assert_eq!(done.mem.read(0x100000, 4), 1);
            assert_eq!(
                done.mem.read(0x100004, 4),
                u64::from(sign | u32::from(mode & 0x10 != 0)),
                "mode {mode:x}"
            );
        }
    }
}
