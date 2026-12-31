use super::common::*;
use relift_gpu_spvi::Module;

#[test]
fn ps5_compute_compares_publish_whole_masks_before_exec_restore() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let sparse = 0x9000_0005_8000_00f3u64;
    for width in [32, 64] {
        let mut o = Options::compute_wave(2, [99, 1, 1], 0, 0);
        o.wave64 = width == 64;
        o.float_mode = 0xc0;
        let inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![u32::MAX; 99 * 8],
            inputs: vec![],
            outputs: vec![],
        };
        let mut code = vec![vop2(26, 1, int(5), 0), sop1(4, 8, EXEC_LO)];
        for k in 0..width / 32 {
            code.push(
                [
                    sop2(14, EXEC_LO + k, EXEC_LO + k, LIT),
                    vec![(sparse >> (32 * k)) as u32],
                ]
                .concat(),
            );
        }
        code.extend([
            vop3(0xab, 10, [v(0), int(35), 0]),
            vopc(201, int(33), 0),
            vop1(1, 2, v(0)),
            vop1(1, 3, int(0)),
            vopc(49, int(31), 2),
            sop1(4, 12, EXEC_LO),
            sop1(4, EXEC_LO, 8),
        ]);
        for (k, reg) in [10, 11, VCC_LO, VCC_HI, 12, 13, EXEC_LO, EXEC_HI]
            .into_iter()
            .enumerate()
        {
            if width == 64 || k % 2 == 0 {
                code.push(vop1(1, k as u32 + 4, reg));
            }
        }
        code.extend([
            global(30, 0, 1, 4, 0, 0),
            global(30, 0, 1, 8, 0, 16),
            sopp(12, 0),
        ]);
        let p = Isa::Ps5.decode_all(&prog(&code)).unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        for wave in 0..99u32.div_ceil(width) {
            let base = wave * width;
            let count = width.min(99 - base);
            let r = execute_module(&spv, &o, &inv, [0; 3], wave);
            assert_eq!(r.abi[ABI_FAULT as usize], 0);
            let valid = u64::MAX >> (64 - count);
            let ballot = |predicate: fn(u32) -> bool| {
                (0..count)
                    .filter(|l| predicate(base + l))
                    .fold(0u64, |acc, l| acc | 1 << l)
                    & sparse
            };
            let masks = [
                ballot(|x| x <= 35),
                ballot(|x| x > 33),
                ballot(|x| x > 31),
                valid,
            ];
            for lane in base..base + count {
                for (k, mask) in masks.iter().enumerate() {
                    let at = lane as usize * 8 + 2 * k;
                    assert_eq!(r.mem[at], *mask as u32);
                    if width == 64 {
                        assert_eq!(r.mem[at + 1], (*mask >> 32) as u32);
                    }
                }
            }
        }
    }
}

#[test]
fn ps5_wave64_rows_stage_aliased_sources_on_each_half() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 128],
        inputs: vec![],
        outputs: vec![],
    };
    let mask = 0xfeff_ffdf_ffff_fff7u64;
    for (op, ctrl, rows) in [
        (37u32, 0x111, 0xad),
        (37, 0x911, 0x4f),
        (19, 0x1b, 0xff),
        (3, 0x1b, 0xff),
        (15, 0x111, 0x5f),
        (16, 0x1b, 0xff),
    ] {
        let mut perm = vop3(888, 3, [v(3), 4, 6]);
        perm[0] |= 2 << 11;
        let bias = if op <= 16 { 0x3f800000u32 } else { 0 };
        let p = prog(&[
            vop2(26, 1, int(2), 0),
            vec![vop2(29, 2, 255, 0)[0], bias],
            vop1(1, 3, v(0)),
            [sop1(3, 4, LIT), vec![0x89abcdef]].concat(),
            [sop1(3, 6, LIT), vec![0x01234567]].concat(),
            [sop1(3, EXEC_LO, LIT), vec![mask as u32]].concat(),
            [sop1(3, EXEC_HI, LIT), vec![(mask >> 32) as u32]].concat(),
            vec![vop2(op, 2, 250, 2)[0], (rows << 24) | (ctrl << 8) | 2],
            perm,
            sop1(4, EXEC_LO, int(-1)),
            global(28, 0, 1, 2, 0, 0),
            global(28, 0, 1, 3, 0, 256),
            sopp(12, 0),
        ]);
        let code = Isa::Ps5.decode_all(&p).unwrap();
        let spv = Isa::Ps5.lower(&code, &o).unwrap();
        spirv_val(&spv);
        let r = execute_module(&spv, &o, &inv, [0; 3], 0);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
        for l in 0..64u32 {
            let on = |k: u32| mask >> k & 1 != 0;
            let src = if ctrl & 511 == 0x111 {
                l.wrapping_sub(1)
            } else {
                l ^ 3
            };
            let y = bias + l;
            let want = if !on(l)
                || (ctrl != 0x911 && (l / 16 != src / 16 || !on(src)))
                || rows >> (4 + l / 16) & 1 == 0
                || rows >> (l / 4 % 4) & 1 == 0
            {
                y
            } else {
                let x = if l / 16 == src / 16 && on(src) {
                    bias + src
                } else {
                    0
                };
                match op {
                    37 => x + y,
                    3 => (f32::from_bits(x) + f32::from_bits(y)).to_bits(),
                    16 => x.max(y),
                    _ => x.min(y),
                }
            };
            assert_eq!(r.mem[l as usize], want, "op {op} lane {l}");
            assert_eq!(
                r.mem[64 + l as usize],
                if !on(l) {
                    l
                } else if on(l ^ 31) {
                    l ^ 31
                } else {
                    0
                },
                "perm lane {l}"
            );
        }
    }
}

#[test]
fn ps5_exp_log_masked_compute_widths() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 64],
        inputs: vec![],
        outputs: vec![],
    };
    for width in [32, 64] {
        let mut o = Options::compute_wave(2, [width, 1, 1], 0, 0);
        o.wave64 = width == 64;
        o.float_mode = 0xc0;
        o.ieee = false;
        for (inst, expected) in [
            (vop1(37, 1, v(2)), 0x40800000),
            (vop1(39, 1, v(2)), 0x3f800000),
            (vec![0x7e024ef9, 0x00060602], 0x3f800000),
        ] {
            let mut code = vec![
                vop2(26, 3, int(2), 0),
                vop1(1, 1, int(7)),
                [vop1(1, 2, LIT), vec![0x40000000]].concat(),
            ];
            if o.wave64 {
                code.push(sop1(3, EXEC_LO, int(0)));
            }
            code.push(inst);
            code.push(sop1(3, EXEC_LO, int(-1)));
            code.push(global(28, 0, 3, 1, 0, 0));
            let program = Isa::Ps5.decode_all(&prog(&code)).unwrap();
            let spv = Isa::Ps5.lower(&program, &o).unwrap();
            spirv_val(&spv);
            let out = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(out.abi[ABI_FAULT as usize], 0);
            for (lane, &value) in out.mem.iter().enumerate() {
                let want = match (width, lane) {
                    (64, 0..32) => 7,
                    (32, 32..) => u32::MAX,
                    _ => expected,
                };
                assert_eq!(value, want, "width={width} lane={lane}");
            }
        }
    }
}

#[test]
fn ps5_wave64_image_fault_uses_both_halves() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options, fault};
    let mut o = Options::compute_wave(16, [33, 1, 1], 0, 0);
    o.wave64 = true;
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 64],
        inputs: vec![],
        outputs: vec![],
    };
    let mut faults = Vec::new();
    for op in [0, 8] {
        for high in [0, 1] {
            let words = prog(&[
                sop1(3, EXEC_LO, int(0)),
                sop1(3, EXEC_HI, int(high)),
                mimg(op, 1, 1, true, [0, 4, 2, 0]),
            ]);
            let p = Isa::Ps5.decode_all(&words).unwrap();
            let spv = Isa::Ps5.lower(&p, &o).unwrap();
            spirv_val(&spv);
            let r = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(r.mem, inv.mem);
            faults.push(r.abi[ABI_FAULT as usize]);
        }
    }
    assert_eq!(faults, [0, fault::IMAGE, 0, fault::IMAGE]);
}

#[test]
fn ps5_wave64_lane_access_finds_the_first_active_bit_or_zero() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 192],
        inputs: vec![],
        outputs: vec![],
    };
    for (lo, hi, expected) in [
        (0u32, 0u32, 0),
        (0, 1, 32),
        (0, 1 << 31, 63),
        (1 << 31, 1, 31),
    ] {
        let p = prog(&[
            vop2(26, 1, int(2), 0),
            sop1(3, 8, int(-1)),
            [sop1(3, EXEC_LO, LIT), vec![lo]].concat(),
            [sop1(3, EXEC_HI, LIT), vec![hi]].concat(),
            vop1(2, 9, v(0)),
            vop3(865, 3, [int(42), 8, 0]),
            vop3(864, 10, [v(3), 8, 0]),
            sop1(4, EXEC_LO, int(-1)),
            vop1(1, 2, 9),
            global(28, 0, 1, 2, 0, 0),
            vop1(1, 2, 10),
            global(28, 0, 1, 2, 0, 256),
            global(28, 0, 1, 3, 0, 512),
            sopp(12, 0),
        ]);
        let code = Isa::Ps5.decode_all(&p).unwrap();
        let spv = Isa::Ps5.lower(&code, &o).unwrap();
        spirv_val(&spv);
        let r = execute_module(&spv, &o, &inv, [0; 3], 0);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
        assert_eq!(r.mem[..64], [expected; 64]);
        assert_eq!(r.mem[64..128], [42; 64]);
        assert_eq!(r.mem[128..191], [0; 63]);
        assert_eq!(r.mem[191], 42);
    }
}

#[test]
fn ps5_wave64_masks_follow_the_actual_tail() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let words = prog(&[
        vop2(26, 3, int(2), 0),
        vop3(869, 1, [int(-1), int(0), 0]),
        vop3(870, 1, [int(-1), v(1), 0]),
        global(28, 0, 3, 1, 0, 0),
        vopc(193, int(31), 1),
        sopp(6, 8),
        vop2(1, 2, int(7), 1),
        sop1(36, 8, VCC_LO),
        sopp(4, 5),
        sopp(8, 4),
        sop2(17, EXEC_LO, EXEC_LO, 8),
        global(28, 0, 3, 2, 0, 512),
        sopp(12, 0),
    ]);
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 256],
        inputs: vec![],
        outputs: vec![],
    };
    for n in [33u32, 64, 65] {
        let mut o = Options::compute_wave(2, [n, 1, 1], 0, 0);
        o.wave64 = true;
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        for wave in 0..n.div_ceil(64) {
            let r = execute_module(&spv, &o, &inv, [0; 3], wave);
            assert_eq!(r.abi[ABI_FAULT as usize], 0);
            for id in 0..128u32 {
                let active = id / 64 == wave && id < n;
                assert_eq!(
                    r.mem[id as usize],
                    if active { id % 64 } else { u32::MAX },
                    "n={n} wave={wave} lane={id}"
                );
                assert_eq!(
                    r.mem[128 + id as usize],
                    if active && wave == 0 {
                        if id < 32 { 7 } else { id }
                    } else {
                        u32::MAX
                    },
                    "mask n={n} wave={wave} lane={id}"
                );
            }
        }
    }
}

#[test]
fn ps5_wave64_carry_consumes_the_corresponding_half() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let words = prog(&[
        vop2(26, 3, int(2), 0),
        [sop1(3, 6, LIT), vec![0xffff_ffe0]].concat(),
        vop3b(783, 1, 8, [6, v(0), 0]),
        vop3(257, 2, [int(7), v(0), 8]),
        global(28, 0, 3, 2, 0, 0),
        vopc(193, int(31), 0),
        vop2(40, 4, int(-1), 0),
        global(28, 0, 3, 4, 0, 256),
        vop2(1, 5, int(7), 0),
        global(28, 0, 3, 5, 0, 512),
        sopp(12, 0),
    ]);
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 192],
        inputs: vec![],
        outputs: vec![],
    };
    let r = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(r.abi[ABI_FAULT as usize], 0);
    for i in 0..64u32 {
        let j = i as usize;
        assert_eq!(r.mem[j], if i < 32 { 7 } else { i });
        assert_eq!(r.mem[64 + j], if i < 32 { i.wrapping_sub(1) } else { i });
        assert_eq!(r.mem[128 + j], if i == 0 { 7 } else { i });
    }
}

#[test]
fn ps5_wave64_mask_alias_reads_the_original_scalar() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 192],
        inputs: vec![],
        outputs: vec![],
    };
    for (op, want) in [
        (193, 0xfffffe00u32),
        (194, 0x100),
        (195, 0xffffff00),
        (196, 0xff),
        (197, 0xfffffeff),
        (198, 0x1ff),
        (131, 0xffffff00),
        (3, 0xffffff00),
        (13, 0xfffffeff),
        (225, 0xfffffe00),
        (227, 0xffffff00),
        (228, 0xff),
        (230, 0x1ff),
        (783, 0xff),
        (793, 0xff),
    ] {
        let wide = (225..=230).contains(&op);
        let float = op == 3 || op == 13;
        let scalar = if float { 0x3f800028 } else { 40 };
        let mut cases = Vec::new();
        for k in 0..=u32::from(!wide) {
            if op >= 783 {
                cases.push((8, vop3b(op, 6, 8, [8 + k, v(4), 0])));
                continue;
            }
            cases.push((VCC_LO, vopc(op, VCC_LO + k, 4)));
            cases.push((8, vop3(op, 8, [8 + k, v(4), 0])));
            if !wide {
                cases.push((8, vec![vopc(op, 249, 4)[0], 0x06868808 | k]));
            }
        }
        for (d, insn) in cases {
            let p = prog(&[
                vop2(26, 1, int(2), 0),
                vop2(27, 4, int(31), 0),
                vec![vop2(29, 4, 255, 4)[0], if float { 0x3f800020 } else { 32 }],
                if op == 783 {
                    vop1(55, 4, v(4))
                } else {
                    vop1(1, 5, int(0))
                },
                [sop1(3, d, LIT), vec![scalar]].concat(),
                [sop1(3, d + 1, LIT), vec![if wide { 0 } else { scalar }]].concat(),
                insn,
                vop1(1, 2, d),
                vop1(1, 3, d + 1),
                global(28, 0, 1, 2, 0, 0),
                global(28, 0, 1, 3, 0, 256),
                global(28, 0, 1, 6, 0, 512),
                sopp(12, 0),
            ]);
            let code = Isa::Ps5.decode_all(&p).unwrap();
            let spv = Isa::Ps5.lower(&code, &o).unwrap();
            spirv_val(&spv);
            let r = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(r.abi[ABI_FAULT as usize], 0);
            assert_eq!(r.mem[..128], [want; 128], "op {op}");
            if op >= 783 {
                for j in 0..64 {
                    let lane = j as u32 % 32 + 32;
                    assert_eq!(
                        r.mem[128 + j],
                        if op == 783 {
                            39u32.wrapping_sub(lane)
                        } else {
                            lane.wrapping_sub(40)
                        }
                    );
                }
            }
        }
    }
}

#[test]
fn ps5_wave64_scalar_compare_alias_uses_original_pair() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0x57575757; 128],
        inputs: vec![],
        outputs: vec![],
    };
    for (a, want) in [(1, u32::MAX), (3, 0)] {
        for (d, hi, b, insn) in [
            (VCC_LO, 0, int(2), vop3(230, VCC_LO, [10, VCC_LO, 0])),
            (8, 0, int(2), vop3(227, 8, [8, 10, 0])),
            (
                8,
                if a == 1 { 0x3e800000 } else { 0x3f800000 },
                240,
                vec![0x7c0614f9, 0x86868809],
            ),
        ] {
            let p = prog(&[
                vop2(26, 1, int(2), 0),
                sop1(3, d, int(a)),
                [sop1(3, d + 1, LIT), vec![hi]].concat(),
                sop1(3, 10, b),
                sop1(3, 11, int(0)),
                insn,
                vop1(1, 2, d),
                vop1(1, 3, d + 1),
                global(28, 0, 1, 2, 0, 0),
                global(28, 0, 1, 3, 0, 256),
                sopp(12, 0),
            ]);
            let code = Isa::Ps5.decode_all(&p).unwrap();
            let spv = Isa::Ps5.lower(&code, &o).unwrap();
            spirv_val(&spv);
            let r = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(r.abi[ABI_FAULT as usize], 0);
            assert_eq!(r.mem, [want; 128]);
        }
    }
}

#[test]
fn ps5_sdwa_float_inline_uses_the_compare_width() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let o = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::compute_wave(2, [64, 1, 1], 0, 0)
    };
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0x5757_5757; 128],
        inputs: vec![],
        outputs: vec![],
    };
    for (op, inline, rhs, control, expected) in [
        (237, 242, 0x4400_3c00, 0x8686_0000, 0),
        (237, 242, 0x7c00_0000, 0x8686_0000, u32::MAX),
        (237, 242, 0x3c00_7c00, 0x8586_0000, 0),
        (237, 248, 0x3118_4000, 0x8586_0000, 0),
        (13, 242, 0x3f80_0000, 0x8686_0000, 0),
    ] {
        let code = prog(&[
            vop2(26, 1, int(2), 0),
            [sop1(3, 5, LIT), vec![rhs]].concat(),
            vec![vopc(op, 249, 5)[0], control | inline],
            vop1(1, 2, VCC_LO),
            vop1(1, 3, VCC_HI),
            global(28, 0, 1, 2, 0, 0),
            global(28, 0, 1, 3, 0, 256),
            sopp(12, 0),
        ]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        let r = execute_module(&spv, &o, &inv, [0; 3], 0);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
        assert_eq!(r.mem, [expected; 128], "SDWA inline width {op}/{inline}");
    }
    let code = prog(&[vec![vopc(237, 249, 5)[0], 0x8685_00f2]]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    let err = Isa::Ps5.lower(&p, &o).unwrap_err();
    assert!(err.to_string().contains("upper half of SDWA inline"));
}

#[test]
fn ps5_wave64_sdwa_vcc_scalar_aliases_snapshot_both_sources() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let o = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::compute_wave(2, [64, 1, 1], 0, 0)
    };
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0x5757_5757; 128],
        inputs: vec![],
        outputs: vec![],
    };
    let exec = [0x35a9c6f1, 0x83fc9d37];
    for (lo, hi, source) in [
        (1.0f32, 0.0f32, 1.0f32),
        (0., 1., -1.),
        (-1., 2., 1.),
        (2., -1., 0.),
    ] {
        for (op, src0, src1, take) in [
            (13, VCC_LO, 10, lo != source),
            (3, 10, VCC_LO + 1, source <= hi),
            (6, 10, VCC_LO, source >= lo),
        ] {
            let literal = |dst, bits| [sop1(3, dst, LIT), vec![bits]].concat();
            let code = prog(&[
                vop2(26, 1, int(2), 0),
                literal(VCC_LO, lo.to_bits()),
                literal(VCC_LO + 1, hi.to_bits()),
                literal(10, source.to_bits()),
                literal(EXEC_LO, exec[0]),
                literal(EXEC_LO + 1, exec[1]),
                vec![vopc(op, 249, src1)[0], 0x8686_0000 | src0],
                literal(EXEC_LO, u32::MAX),
                literal(EXEC_LO + 1, u32::MAX),
                vop1(1, 2, VCC_LO),
                vop1(1, 3, VCC_LO + 1),
                global(28, 0, 1, 2, 0, 0),
                global(28, 0, 1, 3, 0, 256),
                sopp(12, 0),
            ]);
            let p = Isa::Ps5.decode_all(&code).unwrap();
            let spv = Isa::Ps5.lower(&p, &o).unwrap();
            spirv_val(&spv);
            let r = execute_module(&spv, &o, &inv, [0; 3], 0);
            assert_eq!(r.abi[ABI_FAULT as usize], 0);
            let want = if take { exec } else { [0; 2] };
            let (halves, tail) = r.mem.as_chunks::<64>();
            assert!(tail.is_empty());
            assert_eq!(halves, &[[want[0]; 64], [want[1]; 64]], "opcode {op}");
        }
    }
    for (op, src0, src1, control) in [
        (13, VCC_LO + 1, 10, 0x8686_0000),
        (3, 10, VCC_LO, 0x8686_0000),
        (6, 10, VCC_LO + 1, 0x8686_0000),
        (6, VCC_LO + 1, VCC_LO, 0x8686_0000),
        (6, 10, 8, 0x8686_8800),
        (13, VCC_LO, 10, 0x8696_0000),
    ] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![vopc(op, 249, src1)[0], control | src0]]))
            .unwrap();
        let error = Isa::Ps5.lower(&p, &o).unwrap_err().to_string();
        assert!(error.contains("wave64 overlap"), "{error}");
    }
}

#[test]
fn ps5_wave64_compute_does_not_inherit_depth_retirement_alias() {
    let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    for src in [VCC_LO, VCC_LO + 1] {
        let p = Isa::Ps5.decode_all(&prog(&[vopc(1, src, 0)])).unwrap();
        let e = Isa::Ps5.lower(&p, &o).unwrap_err();
        assert!(e.to_string().contains("wave64 overlap"), "{e}");
    }
}

#[test]
fn ps5_wave64_refuses_unproved_pass_dependencies() {
    let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    for (words, why) in [
        (vopc(129, VCC_LO, 0), "wave64 overlap"),
        (vop3(129, 8, [8, v(0), 0]), "wave64 overlap"),
        (vop3(129, 8, [9, v(0), 0]), "wave64 overlap"),
        (vop3(193, 8, [8, 10, 0]), "wave64 overlap"),
        (vop3(230, 8, [10, 8, 0]), "wave64 overlap"),
        (vop3(227, 8, [10, 8, 0]), "wave64 overlap"),
        (vop3(227, 8, [8, 8, 0]), "wave64 overlap"),
        (vec![0x7c0614f9, 0x86868808], "wave64 overlap"),
        (vop3b(784, 6, 8, [8, v(0), 0]), "wave64 overlap"),
        (vop3(864, 8, [v(3), 8, 0]), "wave64 overlap"),
        (vec![vop2(37, 2, 250, 0)[0], 0x4f0b1102], "V_ADD_NC_U32"),
        (vop3(888, 2, [v(2), 4, 6]), "V_PERMLANEX16_B32"),
        (sopk(27, 16, 0), "S_SUBVECTOR_LOOP_BEGIN"),
        (sopk(28, 16, 0), "S_SUBVECTOR_LOOP_END"),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        let e = Isa::Ps5.lower(&p, &o).unwrap_err();
        assert!(e.to_string().contains(why), "{e}");
    }
}

#[test]
fn ps5_wave64_single_lane_group_store_has_a_bounded_address() {
    let words = [
        0x7e000202, 0x34000082, 0x7e020202, 0xdc708000, 0x100, 0xbf810000,
    ];
    let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(2, [1, 1, 1], 1, 0);
    o.wave64 = true;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);

    let mut aliasing = words;
    aliasing[1] ^= 2;
    let p = Isa::Ps5.decode_all(&aliasing).unwrap();
    assert!(relift_gpu_amdgpu::lower::ps5_group_store(&p, o.user_sgprs).is_none());

    let mut wide = relift_gpu_amdgpu::lower::Options::compute_wave(2, [2, 1, 1], 1, 0);
    wide.wave64 = true;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    spirv_val(&Isa::Ps5.lower(&p, &wide).unwrap());
}

#[test]
fn ps5_permlanex16_stages_both_rows() {
    let mut w = Wave::new();
    w.v[2] = std::array::from_fn(|i| 100 + i as u32);
    w.s[4] = 0x89abcdef;
    w.s[6] = 0x01234567;
    let exec = 0xfffeff7fu32;
    w.s[EXEC_LO as usize] = exec;
    {
        let flags = 2;
        let mut words = vop3(888, 2, [v(2), 4, 6]);
        words[0] |= flags << 11;
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        let module = Isa::Ps5.lower(&p, &options()).unwrap();
        spirv_val(&module);
        let out = run_module(&Module::parse(&module), &w);
        for l in 0..32 {
            let src = 31 - l;
            let want = if exec >> l & 1 == 0 {
                w.v[2][l]
            } else if exec >> src & 1 == 0 {
                0
            } else {
                w.v[2][src]
            };
            assert_eq!(out.v[2][l], want, "lane {l} flags {flags}");
        }
    }
    for (lo, hi) in [
        (0, 0),
        (1 << 11, 0),
        (3 << 11, 0),
        (6 << 11, 0),
        (2 << 11 | 1 << 8, 0),
        (2 << 11 | 1 << 15, 0),
        (2 << 11, 1 << 27),
        (2 << 11, 1 << 29),
    ] {
        let mut words = vop3(888, 2, [v(2), 4, 6]);
        words[0] |= lo;
        words[1] |= hi;
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        assert!(Isa::Ps5.lower(&p, &options()).is_err());
    }
}

#[test]
fn ps5_mode_c0_refuses_unimplemented_vop3_omod() {
    let p = Isa::Ps5
        .decode_all(&prog(&[vop3m(259, 10, [v(2), v(3), 0], 0, 0, 3)]))
        .unwrap();
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let result = Isa::Ps5.lower(&p, &o);
    assert!(result.is_err_and(|e| e.to_string().contains("VOP3 OMOD")));
}

#[test]
fn ps5_mode_c0_preserves_raw_bits_and_flushes_numeric_values() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let mut w = Wave::new();
    w.splat(1, 1);
    w.splat(2, 0x80000001);
    w.splat(3, 0x00800001);
    w.splat(4, 0x00800000);
    w.splat(5, 0x80000000);
    w.splat(6, 0x7f800001);
    w.splat(7, 0x7e800000);
    w.splat(8, 0x10);
    let p = Isa::Ps5
        .decode_all(&prog(&[
            vop1(1, 11, v(1)),
            vop2(8, 12, v(1), 7),
            vop2(4, 13, v(4), 3),
            vop2(4, 14, v(3), 4),
            vop2(15, 15, v(1), 2),
            vop2(16, 16, v(1), 2),
            vop2(15, 17, v(6), 4),
            vop2(16, 18, v(4), 6),
            vop3(337, 19, [v(6), v(1), v(2)]),
            vop3(340, 20, [v(6), v(1), v(2)]),
            vop1(13, 21, v(2)),
            vopc(136, v(2), 8),
            vop1(1, 22, VCC_LO),
            vopc(2, v(1), 5),
            vop1(1, 23, VCC_LO),
            vop1(6, 24, v(1)),
            vop2(3, 25, v(2), 5),
            vop2(3, 26, v(1), 2),
            vop2(4, 27, v(5), 1),
        ]))
        .unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let modes = |spv: &[u32]| {
        let mut modes = Vec::new();
        let mut words = &spv[5..];
        while !words.is_empty() {
            let (ins, rest) = words.split_at((words[0] >> 16) as usize);
            if ins[0] as u16 == 16 && ins.len() == 4 {
                modes.push(ins[2]);
            }
            words = rest;
        }
        modes
    };
    o.native_f32_flush = true;
    let native = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&native);
    let hw = modes(&native);
    assert!(!hw.contains(&4459));
    assert!(hw.contains(&4460));
    assert!(hw.contains(&4461));
    assert!(hw.contains(&4462));
    let modes = modes(&spv);
    assert!(!modes.contains(&4459));
    assert!(!modes.contains(&4460));
    assert!(modes.contains(&4461));
    assert!(modes.contains(&4462));
    let result = run_module(&Module::parse(&spv), &w);
    for (r, want) in [
        1,
        0,
        0x80000000,
        0,
        0x80000000,
        0,
        0x00800000,
        0x00800000,
        0x80000000,
        0,
        0,
        u32::MAX,
        u32::MAX,
        1f32.to_bits(),
        0x80000000,
        0,
        0x80000000,
    ]
    .into_iter()
    .enumerate()
    {
        assert_eq!(result.v[r + 11], [want; 32], "v{}", r + 11);
    }
}

#[test]
fn ps5_mad_double_scales_the_flushed_result() {
    check_double(0xd5410001, 0x04120702, 4, "V_MAD_F32");
    check_double(0xd51f0001, 0x02020702, 1, "V_MAC_F32");
}

fn check_double(opcode: u32, src: u32, acc: usize, name: &str) {
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![opcode, src | 0x08000000]]))
        .unwrap();
    let mut w = Wave::new();
    for bits in [src | 0x10000000, src | 0x18000000, src | 0x28000000] {
        let p = Isa::Ps5.decode_all(&prog(&[vec![opcode, bits]])).unwrap();
        assert!(
            Isa::Ps5
                .lower(&p, &options())
                .is_err_and(|e| e.to_string().contains(name))
        );
    }
    for (ieee, mode, scale) in [
        (false, 0, true),
        (false, 0x10, true),
        (false, 0x20, false),
        (false, 0xc0, true),
        (true, 0xc0, false),
        (false, 0xf0, false),
    ] {
        let mut o = options();
        o.ieee = ieee;
        o.float_mode = mode;
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        let m = Module::parse(&spv);
        let plain = Isa::Ps5.decode_all(&prog(&[vec![opcode, src]])).unwrap();
        let plain = Module::parse(&Isa::Ps5.lower(&plain, &o).unwrap());
        for nan in [0x7fc01234, 0xff800001] {
            w.splat(2, nan);
            w.splat(3, 0x3f800000);
            w.splat(acc, 0);
            let out = run_module(&m, &w).v[1];
            assert!(f32::from_bits(out[0]).is_nan());
            assert_eq!(out, run_module(&plain, &w).v[1]);
        }
        for (a, b, c, plain, doubled) in [
            (0x3f800000, 0x40000000, 0x3f800000, 0x40400000, 0x40c00000),
            (0x80000000, 0x3f800000, 0x80000000, 0x80000000, 0),
            (0x00800000, 0x3f800000, 0x807fffff, 0x00800000, 0x01000000),
            (0x00800000, 0x3f800000, 0x80ffffff, 0x80000000, 0),
            (0xff7fffff, 0x3f800000, 0, 0xff7fffff, 0xff800000),
            (0x3f800001, 0x3f7ffffe, 0xbf800000, 0, 0),
            (0xff800000, 0x3f800000, 0, 0xff800000, 0xff800000),
        ] {
            w.splat(2, a);
            w.splat(3, b);
            w.splat(acc, c);
            assert_eq!(
                run_module(&m, &w).v[1],
                [if scale { doubled } else { plain }; 32]
            );
        }
    }
}

fn wave64_unary(codeword: Vec<u32>, pairs: &[(u32, u32)], mutations: &[u32]) {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let mut inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 128],
        inputs: vec![],
        outputs: vec![],
    };
    for l in 0..64 {
        inv.mem[l] = pairs[l % pairs.len()].0;
    }
    let lower = |op, o: &Options| {
        let code = prog(&[
            vop2(26, 3, int(2), 0),
            global(12, 2, 3, 0, 0, 0),
            sopp(12, 0),
            op,
            global(28, 0, 3, 1, 0, 256),
            sopp(12, 0),
        ]);
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&code).unwrap(), o)
    };
    let spv = lower(codeword.clone(), &o).unwrap();
    spirv_val(&spv);
    let out = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(out.abi[ABI_FAULT as usize], 0);
    for l in 0..64 {
        assert_eq!(out.mem[64 + l], pairs[l % pairs.len()].1, "lane {l}");
    }
    for &bit in mutations {
        let mut bad = codeword.clone();
        bad[1] ^= 1 << bit;
        assert!(lower(bad, &o).is_err(), "mutation {bit}");
    }
    o.ieee = true;
    assert!(lower(codeword.clone(), &o).is_err());
    o.ieee = false;
    o.float_mode = 0xcc;
    assert!(lower(codeword.clone(), &o).is_err());
    if codeword.len() > 1 {
        o.float_mode = 0xc0;
        o.wave64 = false;
        assert!(lower(codeword, &o).is_err());
    }
}

#[test]
fn ps5_wave64_unary_log_negative() {
    let pairs = [
        (0xc0000000, 0x3f800000),
        (0x40000000, 0xffc00000),
        (0x00000000, 0xff800000),
        (0x807fffff, 0xff800000),
        (0xff800000, 0x7f800000),
        (0x7f800001, 0xff800001),
        (0xffc01234, 0x7fc01234),
        (0xbf800040, 0x3738aa0d),
    ];
    let bad = [8, 11, 13, 14, 16, 19, 21, 23, 24];
    wave64_unary(vec![0x7e024ef9, 0x00160602], &pairs, &bad);
}

#[test]
fn ps5_wave64_log_sdwa_abs_clears_only_sign() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let mut inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0; 128],
        inputs: vec![],
        outputs: vec![],
    };
    let pairs = [
        (0xc0000000, 0x3f800000),
        (0x80000000, 0xff800000),
        (0x807fffff, 0xff800000),
        (0xff800000, 0x7f800000),
        (0xff800001, 0x7f800001),
        (0xffc01234, 0x7fc01234),
        (0xbf800040, 0x3738aa0d),
        (0x3f7fffff, 0xb3b8aa3c),
    ];
    for l in 0..64 {
        inv.mem[l] = pairs[l % 8].0;
    }
    let lower = |bits, o: &Options| {
        let code = prog(&[
            vop2(26, 3, int(2), 0),
            global(12, 2, 3, 0, 0, 0),
            sopp(12, 0),
            vec![0x7e024ef9, bits],
            global(28, 0, 3, 1, 0, 256),
            sopp(12, 0),
        ]);
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&code).unwrap(), o)
    };
    let bits = 0x00260602;
    let spv = lower(bits, &o).unwrap();
    spirv_val(&spv);
    let out = execute_module(&spv, &o, &inv, [0; 3], 0);
    assert_eq!(out.abi[ABI_FAULT as usize], 0);
    for l in 0..64 {
        assert_eq!(out.mem[64 + l], pairs[l % 8].1);
    }
    for bit in [8, 11, 13, 14, 16, 19, 20, 23, 24] {
        assert!(lower(bits ^ (1 << bit), &o).is_err_and(|e| e.to_string().contains("V_LOG_F32")));
    }
    o.wave64 = false;
    assert!(lower(bits, &o).is_err());
}

#[test]
fn ps5_literal_and_sdwa_dword_inputs() {
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xf5ff_ffff;
    w.s[M0 as usize] = 10;
    w.splat(2, 0x40000000);
    w.v[7] = std::array::from_fn(|l| 0x12348000 | l as u32);
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let code = prog(&[
        vec![0x7e0c4aff, 0x40000000],
        vec![0x7e104eff, 0x40000000],
        vec![0x7e1256ff, 0x40000000],
        vec![0x7e144af9, 0x00060602],
        vec![0x7e1656f9, 0x00060602],
        vec![0x7e0a84f9, 0x00060607],
        vec![0x7e1886f9, 0x00060605],
        vec![0x7e1a88f9, 0x00060605],
    ]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let out = run_module(&Module::parse(&spv), &w);
    assert_eq!(out.fault, 0);
    for l in 0..32 {
        let active = w.s[EXEC_LO as usize] >> l & 1 != 0;
        for (reg, expected) in [
            (6, 0x40800000),
            (8, 0x3f800000),
            (9, 0x3f000000),
            (10, 0x40800000),
            (11, 0x3f000000),
            (15, w.v[7][l]),
            (12, w.v[7][l]),
            (23, w.v[7][l]),
        ] {
            assert_eq!(out.v[reg][l], if active { expected } else { w.v[reg][l] });
        }
    }
}

#[test]
fn ps5_log_exp_bound_table_reads() {
    use relift_gpu_nv::spirv::op;
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    for (opcode, coefficients) in [(39, 9), (37, 4)] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vop1(opcode, 1, v(2))]))
            .unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        let mut words = &spv[5..];
        let mut tables = Vec::new();
        let mut reads = 0;
        while !words.is_empty() {
            let (ins, rest) = words.split_at((words[0] >> 16) as usize);
            match ins[0] as u16 {
                op::VARIABLE if ins[3] == 6 => tables.push(ins[2]),
                op::ACCESS_CHAIN if tables.contains(&ins[3]) => reads += 1,
                _ => {}
            }
            words = rest;
        }
        assert_eq!(tables.len(), 1);
        assert_eq!(reads, coefficients + 3, "excess cubic probes: {reads}");
    }
}

#[test]
fn ps5_log_matches_native_dword_forms_only() {
    let mut w = Wave::new();
    let pairs = [
        (0, 0xff800000),
        (0x80000000, 0xff800000),
        (0x007fffff, 0xff800000),
        (0x807fffff, 0xff800000),
        (0x00800000, 0xc2fc0000),
        (0x80800000, 0xffc00000),
        (0x3f800000, 0),
        (0x3f800001, 0x3438aa3b),
        (0x3f800040, 0x3738aa0d),
        (0x3f83ffff, 0x3d35d66f),
        (0x3f840000, 0x3d35d69c),
        (0x3f880001, 0x3db31fce),
        (0x3fffffff, 0x3f7fffff),
        (0x3f7fffff, 0xb3b8aa3c),
        (0x3f7c0000, 0xbcba1f74),
        (0x3f7ffff0, 0xb5b8aa41),
        (0x7f800000, 0x7f800000),
        (0xff800000, 0xffc00000),
        (0x7fc01234, 0x7fc01234),
        (0xff800001, 0xff800001),
    ];
    for (lane, (x, _)) in pairs.iter().enumerate() {
        w.v[2][lane] = *x;
    }
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    for part in [vop1(39, 1, v(2)), vec![0x7e024ef9, 0x00060602]] {
        let p = Isa::Ps5.decode_all(&prog(&[part])).unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        let out = run_module(&Module::parse(&spv), &w);
        for (lane, (x, y)) in pairs.iter().enumerate() {
            assert_eq!(out.v[1][lane], *y, "{x:08x}");
        }
        for (mode, ieee) in [(0xf0, false), (0xc0, true), (0xc1, false)] {
            let mut other = options();
            other.float_mode = mode;
            other.ieee = ieee;
            assert!(
                Isa::Ps5
                    .lower(&p, &other)
                    .is_err_and(|e| e.to_string().contains("V_LOG_F32"))
            );
        }
    }
    for bit in [8, 11, 13, 14, 16, 19, 20, 21, 23, 24] {
        let part = vec![0x7e024ef9, 0x00060602 ^ (1 << bit)];
        let q = Isa::Ps5.decode_all(&prog(&[part])).unwrap();
        assert!(
            Isa::Ps5
                .lower(&q, &o)
                .is_err_and(|e| e.to_string().contains("V_LOG_F32"))
        );
    }
}

#[test]
fn ps5_exp_matches_native_bits_only_in_measured_mode() {
    let mut w = Wave::new();
    let pairs = [
        (0, 0x3f800000),
        (0x80000000, 0x3f800000),
        (1, 0x3f800000),
        (0x807fffff, 0x3f800000),
        (0x3f80002c, 0x4000001e),
        (0x3f80477b, 0x40003196),
        (0x3f000000, 0x3fb504f3),
        (0xbf800001, 0x3efffffe),
        (0xc2fc0000, 0x00800000),
        (0xc2fc0001, 0),
        (0x42ffffff, 0x7f7fffa7),
        (0x43000000, 0x7f800000),
        (0x7f800000, 0x7f800000),
        (0xff800000, 0),
        (0x7fc01234, 0x7fc01234),
        (0xff800001, 0xff800001),
    ];
    for (lane, (x, _)) in pairs.iter().enumerate() {
        w.v[2][lane] = *x;
    }
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5.decode_all(&prog(&[vop1(37, 1, v(2))])).unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let out = run_module(&Module::parse(&spv), &w);
    for (lane, (x, y)) in pairs.iter().enumerate() {
        assert_eq!(out.v[1][lane], *y, "{x:08x}");
    }
    for part in [vop1(37, 1, 0), vop3m(421, 1, [v(2), 0, 0], 1, 0, 0)] {
        let q = Isa::Ps5.decode_all(&prog(&[part])).unwrap();
        assert!(
            Isa::Ps5
                .lower(&q, &o)
                .is_err_and(|e| e.to_string().contains("V_EXP_F32"))
        );
    }
    for (mode, ieee) in [(0xf0, false), (0xc0, true), (0xc1, false)] {
        o.float_mode = mode;
        o.ieee = ieee;
        assert!(
            Isa::Ps5
                .lower(&p, &o)
                .is_err_and(|e| e.to_string().contains("V_EXP_F32"))
        );
    }
}

#[test]
fn ps5_reciprocal_matches_radv_and_preserves_nan_bits() {
    let mut w = Wave::new();
    let pairs = [
        (0, 0x7f800000),
        (0x80000000, 0xff800000),
        (1, 0x7f800000),
        (0x807fffff, 0xff800000),
        (0x3f800001, 0x3f7ffffe),
        (0x3f803039, 0x3f7f9fb2),
        (0x3f83e000, 0x3f787a4c),
        (0x3fffffff, 0x3f000001),
        (0x00800000, 0x7e800000),
        (0x7e800000, 0x00800000),
        (0x7e800001, 0),
        (0xff7fffff, 0x80000000),
        (0xff800000, 0x80000000),
        (0x7fc01234, 0x7fc01234),
        (0xff800001, 0xff800001),
    ];
    for (lane, (x, _)) in pairs.iter().enumerate() {
        w.v[2][lane] = *x;
    }
    let p = Isa::Ps5.decode_all(&prog(&[vop1(42, 1, v(2))])).unwrap();
    for mode in [0xc0, 0xf0] {
        let mut o = options();
        o.float_mode = mode;
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        let out = run_module(&Module::parse(&spv), &w);
        for (lane, (x, y)) in pairs.iter().enumerate() {
            assert_eq!(out.v[1][lane], *y, "{x:08x}");
        }
    }
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let ordinary = Isa::Ps5.lower(&p, &o).unwrap();
    let p = Isa::Ps5.decode_all(&prog(&[vop1(43, 1, v(2))])).unwrap();
    assert_eq!(Isa::Ps5.lower(&p, &o).unwrap(), ordinary);
    for (mode, ieee) in [(0xf0, false), (0xc0, true), (0xc1, false)] {
        o.float_mode = mode;
        o.ieee = ieee;
        assert!(
            Isa::Ps5
                .lower(&p, &o)
                .is_err_and(|e| e.to_string().contains("V_RCP_IFLAG_F32"))
        );
    }
    o.float_mode = 0xc0;
    for part in [
        vop1(43, 1, 0),
        vop3m(427, 1, [v(2), 0, 0], 1, 0, 0),
        vop3m(427, 1, [v(2), 0, 0], 0, 1, 0),
    ] {
        let q = Isa::Ps5.decode_all(&prog(&[part])).unwrap();
        assert!(Isa::Ps5.lower(&q, &o).is_err());
    }
    for reg in [0xb910f803, 0xb910f801, 0xb990f801] {
        let q = Isa::Ps5
            .decode_all(&prog(&[vop1(43, 1, v(2)), vec![reg]]))
            .unwrap();
        assert!(Isa::Ps5.lower(&q, &o).is_err());
    }
    assert!(lower_with(&prog(&[vop1(43, 1, v(2))]), &o).is_err());
    assert!(
        Isa::Ps5
            .lower(&p, &options())
            .is_err_and(|e| e.to_string().contains("V_RCP_IFLAG_F32"))
    );
}

#[test]
fn ps5_mad_rounds_twice_and_flushes() {
    let mut wave = Wave::new();
    wave.splat(1, 0xbf800000);
    wave.splat(2, 0x3f800001);
    wave.splat(3, 0x3f7ffffe);
    wave.splat(4, 0xbf800000);
    for (words, expected) in [
        (vec![0x3e020702], 0),
        (vec![0xd5410001, 0x04120702], 0),
        (vec![0x42020702, 0xbf800000], 0),
        (vec![0x40020702, 0x3f7ffffe], 0x3fffffff),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        let spv = Isa::Ps5.lower(&p, &options()).unwrap();
        spirv_val(&spv);
        assert_eq!(run_module(&Module::parse(&spv), &wave).v[1], [expected; 32]);
    }
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0xd5410001, 0x04120702]]))
        .unwrap();
    for mode in [0, 0x30] {
        let mut o = options();
        o.float_mode = mode;
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        for (a, b, c, expected) in [
            (1, 0x7e800000, 0, 0),
            (0x00800000, 0x3f000000, 0x00800000, 0x00800000),
            (0x00800001, 0x3f800000, 0x80800000, 0),
            (0x80800001, 0x3f800000, 0x00800000, 0x80000000),
        ] {
            wave.splat(2, a);
            wave.splat(3, b);
            wave.splat(4, c);
            assert_eq!(run_module(&Module::parse(&spv), &wave).v[1], [expected; 32]);
        }
    }
}

use relift_gpu_amdgpu::lower::Lower;
use relift_gpu_amdgpu::{Decode, Isa};

#[test]
fn ps5_mac_vop2_and_vop3_round_and_clamp_after_accumulating() {
    let cases = [
        ("upper", [2.0f32, 1.0, 0.0], 2.0, 1.0),
        ("lower", [-2.0, 1.0, 0.0], -2.0, 0.0),
        ("one", [0.5, 1.0, 0.5], 1.0, 1.0),
        ("positive zero", [0.0, 1.0, 0.0], 0.0, 0.0),
        ("negative zero", [-0.0, 1.0, -0.0], -0.0, 0.0),
        ("product above one", [2.0, 1.0, -1.5], 0.5, 0.5),
        ("product below zero", [-0.5, 1.0, 0.75], 0.25, 0.25),
        ("accumulator below zero", [1.0, 1.0, -0.5], 0.5, 0.5),
        (
            "positive infinity",
            [f32::INFINITY, 1.0, 0.0],
            f32::INFINITY,
            1.0,
        ),
        (
            "negative infinity",
            [f32::NEG_INFINITY, 1.0, 0.0],
            f32::NEG_INFINITY,
            0.0,
        ),
        (
            "NaN multiplicand",
            [f32::from_bits(0x7fc0_1234), 1.0, 0.5],
            f32::NAN,
            f32::NAN,
        ),
        (
            "NaN multiplier",
            [1.0, f32::from_bits(0x7f80_4321), 0.5],
            f32::NAN,
            f32::NAN,
        ),
        (
            "NaN accumulator",
            [0.5, 1.0, f32::from_bits(0xffc0_2468)],
            f32::NAN,
            f32::NAN,
        ),
        (
            "invalid product",
            [0.0, f32::INFINITY, 0.5],
            f32::NAN,
            f32::NAN,
        ),
        (
            "invalid sum",
            [f32::INFINITY, 1.0, f32::NEG_INFINITY],
            f32::NAN,
            f32::NAN,
        ),
    ];
    let bit_cases = [
        ("input denormal A", [1, 0x7e80_0000, 0], 0, 0),
        ("input denormal B", [0x7e80_0000, 1, 0], 0, 0),
        (
            "input denormal acc",
            [0x0080_0000, 0x3f80_0000, 0x807f_ffff],
            0x0080_0000,
            0x0080_0000,
        ),
        (
            "denormal product",
            [0x0080_0000, 0x3f00_0000, 0x0080_0000],
            0x0080_0000,
            0x0080_0000,
        ),
        (
            "denormal sum",
            [0x0080_0001, 0x3f80_0000, 0x8080_0000],
            0,
            0,
        ),
        (
            "negative denormal sum",
            [0x8080_0001, 0x3f80_0000, 0x0080_0000],
            0x8000_0000,
            0,
        ),
        (
            "positive fused residual",
            [0x3f80_0001, 0x3f80_0001, 0xbf80_0002],
            0,
            0,
        ),
        (
            "product tie to even",
            [0x3f80_0001, 0x3fc0_0000, 0xbfc0_0000],
            0x3480_0000,
            0x3480_0000,
        ),
        (
            "sum tie down to even",
            [0x3f00_0000, 0x3f80_0000, 0x3300_0000],
            0x3f00_0000,
            0x3f00_0000,
        ),
        (
            "sum tie up to even",
            [0x3f00_0001, 0x3f80_0000, 0x3300_0000],
            0x3f00_0002,
            0x3f00_0002,
        ),
    ];
    let vectors: Vec<_> = cases
        .into_iter()
        .map(|(name, src, plain, clamp)| {
            (
                name,
                src.map(f32::to_bits),
                plain.to_bits(),
                clamp.to_bits(),
            )
        })
        .chain(bit_cases)
        .collect();
    let mut wave = Wave::new();
    wave.s[EXEC_LO as usize] = (1 << vectors.len()) - 1;
    for (lane, &(_, [a, b, acc], _, _)) in vectors.iter().enumerate() {
        wave.v[1][lane] = acc;
        wave.v[2][lane] = a;
        wave.v[3][lane] = b;
    }
    let mac3 = vop3(0x11f, 1, [v(2), v(3), 0]);
    let mut clamped_mac3 = mac3.clone();
    clamped_mac3[0] |= 1 << 15;
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    for (words, clamp) in [
        (vop2(31, 1, v(2), 3), false),
        (mac3, false),
        (clamped_mac3, true),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        assert_eq!(p[0].name(), "V_MAC_F32");
        assert_eq!(p[0].field("CLAMP").unwrap_or(0), u32::from(clamp));
        o.dx10_clamp = if clamp { Some(false) } else { None };
        let spv = Isa::Ps5.lower(&p, &o).expect("lower V_MAC_F32");
        for dx10 in [false, true] {
            o.dx10_clamp = Some(dx10);
            let binary = Isa::Ps5
                .lower(&p, &o)
                .expect("lower V_MAC_F32 with known DX10_CLAMP");
            if !clamp {
                assert!(binary == spv, "DX10_CLAMP changed an unclamped MAC module");
                if dx10 {
                    continue;
                }
            }
            spirv_val(&binary);
            let out = run_module(&Module::parse(&binary), &wave);
            for (lane, &(name, _, plain, saturated)) in vectors.iter().enumerate() {
                let want = if clamp { saturated } else { plain };
                let got = out.v[1][lane];
                let context = format!(
                    "{name}: {} CLAMP={clamp} DX10_CLAMP={dx10}",
                    p[0].encoding().name
                );
                if f32::from_bits(want).is_nan() && !(clamp && dx10) {
                    assert!(f32::from_bits(got).is_nan(), "{context}: {got:08x}");
                } else {
                    let want = if f32::from_bits(want).is_nan() {
                        0
                    } else {
                        want
                    };
                    assert_eq!(got, want, "{context}");
                }
            }
            assert_eq!(out.v[1][vectors.len()..], wave.v[1][vectors.len()..]);
            assert_eq!(out.v[2], wave.v[2]);
            assert_eq!(out.v[3], wave.v[3]);
        }
    }
}

#[test]
fn ps5_refusal_names_the_target() {
    let mut o = options();
    o.wave64 = true;
    let err = Isa::Ps5.lower(&[], &o).unwrap_err();
    assert!(
        err.to_string()
            .contains("ps5: unsupported wave64 workgroup program"),
        "{err}"
    );
}

#[test]
fn ps5_distinguishes_unfused_alu() {
    let isa = Isa::Ps5;
    for (words, name) in [
        (vec![0x3e020702], "V_MAC_F32"),
        (vec![0xd51f0001, 0x02020702], "V_MAC_F32"),
        (vec![0xd5410001, 0x04120702], "V_MAD_F32"),
        (vec![0x40020702, 0x40400000], "V_MADMK_F32"),
        (vec![0x42020702, 0x40400000], "V_MADAK_F32"),
    ] {
        let i = isa.decode(&words).expect(name);
        assert_eq!(i.name(), name);
        assert_eq!(i.words(), words.len());
        assert!(Isa::Gfx10_3.decode(&words).is_err());
    }
    for (words, name) in [
        (vec![0x0c140f02], "V_MAC_LEGACY_F32"),
        (vec![0xd506000a, 0x00000902], "V_MAC_LEGACY_F32"),
        (vec![0xd5400001, 0x04120702], "V_MAD_LEGACY_F32"),
    ] {
        let p = isa.decode_all(&prog(&[words])).unwrap();
        assert_eq!(p[0].name(), name);
        assert!(
            isa.lower(&p, &options())
                .unwrap_err()
                .to_string()
                .contains(name)
        );
    }
}
#[test]
fn ps5_half_integer_operands_and_destination() {
    let mut wave = Wave::new();
    wave.splat(1, 0x12345678);
    wave.splat(2, 0x8000ffff);
    wave.splat(3, 0xabcd0001);
    wave.v[2][1] = 0xffff0001;
    wave.s[EXEC_LO as usize] = 3;
    let run = |ops: Vec<u32>| {
        let p = Isa::Ps5.decode_all(&prog(&[ops])).unwrap();
        let spv = Isa::Ps5.lower(&p, &options()).unwrap();
        spirv_val(&spv);
        run_module(&Module::parse(&spv), &wave)
    };
    let low = run(vec![0xd7030001, 0x02020702]);
    assert_eq!(&low.v[1][..3], &[0x12340000, 0x12340002, 0x12345678]);
    let high = run(vec![0xd7034001, 0x0201ff02, 0x1234]);
    assert_eq!(&high.v[1][..3], &[0x12335678, 0x12355678, 0x12345678]);
    for (words, mask) in [
        (vec![0x7d540702], 2),
        (vec![0x7d5a06f9, 0x06060002], 1),
        (vec![0x7d1206f9, 0x06060002], 1),
        (vec![0x7d1206f9, 0x06050002], 3),
    ] {
        assert_eq!(run(words).s[VCC_LO as usize], mask);
    }
    for words in [
        vec![0xd7038001, 0x02020702],
        vec![0xd7030801, 0x02020702],
        vec![0x7d1206f9, 0x06010002],
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        assert!(Isa::Ps5.lower(&p, &options()).is_err());
    }
}

fn fourteen_register_ballot(cmp: u32, ballot: [u64; 2]) {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    use relift_gpu_nv::spirv::op;
    let code = [
        0x34020086, 0xdc388030, 0x02000001, 0xbf8c3f70, 0xbe88047e, 0xbe8a03ff, 0x6242861b,
        0xbe8b03ff, 0x1795ce4a, 0xbeea03ff, 0xaa5533cc, 0xbeeb03ff, 0x379cc9d9, 0x877eff7e,
        0xace75935, 0x877fff7f, 0x835c91db, cmp, 0xbf800005, 0xbe8c047e, 0xbefe0408, 0xbf800005,
        0x7e0c020a, 0x7e0e020b, 0x7e10026a, 0x7e12026b, 0x7e14020c, 0x7e16020d, 0x7e18027e,
        0x7e1a027f, 0xdc788000, 0x00000601, 0xdc788010, 0x00000a01, 0xbbfd0000, 0xbf810000,
    ];
    let mut o = Options::compute_wave(2, [99, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0;
    o.ieee = true;
    o.dx10_clamp = Some(false);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    let mut words = &spv[5..];
    let mut wide_constants = Vec::new();
    let mut interleaved = false;
    while !words.is_empty() {
        let len = (words[0] >> 16) as usize;
        match words[0] as u16 {
            op::CONSTANT if len == 4 && words[3] == 256 => wide_constants.push(words[2]),
            op::TYPE_ARRAY if wide_constants.contains(&words[3]) => interleaved = true,
            _ => {}
        }
        words = &words[len..];
    }
    assert!(interleaved, "wave64 needs the interleaved VGPR layout");
    spirv_val(&spv);
    let mut inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![0x69696969; 99 * 16],
        inputs: vec![],
        outputs: vec![],
    };
    let low = [
        0, 0x8000, 0x7c01, 0xfe02, 0x7e11, 0xfc12, 0x7c00, 0xfc00, 0x3c00, 0xbc00, 1, 0x83ff,
        0x400, 0x7bff, 0xfbff, 0x3800,
    ];
    let high = [
        0, 0x80000000, 0x7ff00001, 0xfff80000, 0x7ff81000, 0xfff00002, 0x7ff00000, 0xfff00000,
        0x3ff00000, 0xbff00000, 0, 0x800fffff, 0x100000, 0x7fefffff, 0xffefffff, 0x3fe00000,
    ];
    for (lane, row) in inv.mem.as_chunks_mut::<16>().0.iter_mut().enumerate() {
        for (k, idx) in [lane % 16, (lane * 7 + lane / 16) % 16]
            .into_iter()
            .enumerate()
        {
            row[12 + 2 * k] = if k == 1 && lane < 24 {
                1 << (lane % 10)
            } else if matches!(idx, 0 | 1 | 6 | 7) && !(48..80).contains(&lane) {
                0
            } else {
                low[idx]
            };
            row[13 + 2 * k] = high[idx];
        }
    }
    let expected = [
        [
            0x6242861b,
            0x1795ce4a,
            ballot[0] as u32,
            (ballot[0] >> 32) as u32,
            0xace75935,
            0x835c91db,
            u32::MAX,
            u32::MAX,
        ],
        [
            0x6242861b,
            0x1795ce4a,
            ballot[1] as u32,
            (ballot[1] >> 32) as u32,
            0xace75935,
            3,
            u32::MAX,
            7,
        ],
    ];
    for (wave, mask) in expected.iter().enumerate() {
        let r = execute_module(&spv, &o, &inv, [0; 3], wave as u32);
        assert_eq!(r.abi[ABI_FAULT as usize], 0);
        for (lane, row) in r.mem.as_chunks::<16>().0.iter().enumerate() {
            if lane / 64 == wave {
                assert_eq!(&row[..8], mask);
                assert_eq!(&row[8..], &inv.mem[lane * 16 + 8..lane * 16 + 16]);
            } else {
                assert_eq!(row, &inv.mem[lane * 16..lane * 16 + 16]);
            }
        }
    }
}

#[test]
fn ps5_wave64_fourteen_register_u64() {
    fourteen_register_ballot(0x7dc20902, [0x010490930c411025, 0x184051001]);
}

#[test]
fn ps5_wave64_fourteen_register_f64() {
    fourteen_register_ballot(0x7c420902, [0x100000020800, 0x300821000]);
}
