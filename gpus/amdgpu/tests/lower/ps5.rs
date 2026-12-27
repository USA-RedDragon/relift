use super::common::*;
use relift_gpu_spvi::Module;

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
    assert!(Isa::Ps5.lower(&p, &o).is_err());

    let mut wide = relift_gpu_amdgpu::lower::Options::compute_wave(2, [2, 1, 1], 1, 0);
    wide.wave64 = true;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    assert!(Isa::Ps5.lower(&p, &wide).is_err());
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
