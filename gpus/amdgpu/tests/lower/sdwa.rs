use super::common::*;
use relift_gpu_amdgpu::{
    Decode, Isa,
    lower::{Lower, Options},
};
use relift_gpu_spvi::Module;

fn sdwa(words: [u32; 2], wave: &Wave) -> Wave {
    let p = Isa::Ps5.decode_all(&prog(&[words.to_vec()])).unwrap();
    let spv = Isa::Ps5.lower(&p, &options()).unwrap();
    spirv_val(&spv);
    run_module(&Module::parse(&spv), wave)
}

#[test]
fn sdwa_class_f32_inspects_bits_in_flush_mode() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0x7d100ef9, 0x86060002]]))
        .unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let module = Module::parse(&spv);
    let modified = Isa::Ps5
        .decode_all(&prog(&[vec![0x7d100ef9, 0x86360002]]))
        .unwrap();
    let signed = Isa::Ps5.lower(&modified, &o).unwrap();
    spirv_val(&signed);
    let signed = Module::parse(&signed);
    let classes = [0, 1, 2, 3, 4, 5, 5, 4, 3, 2];
    let mut w = Wave::new();
    let values = [
        0x7f800001, 0xffc00000, 0xff800000, 0x80800000, 0x807fffff, 0x80000000, 0, 1, 0x00800000,
        0x7f800000,
    ];
    w.v[2] = std::array::from_fn(|lane| values[lane % values.len()]);
    w.s[EXEC_LO as usize] = 0x7fff7fff;
    for mask in (0..10)
        .map(|bit| 1u32 << bit)
        .chain([0x3ff, 0xffffff00, 0xfffffc00, 0x90])
    {
        w.s[7] = mask;
        let expected = (0..32).fold(0, |out, lane| out | ((mask >> (lane % 10) & 1) << lane));
        let result = run_module(&module, &w);
        assert_eq!(
            result.s[VCC_LO as usize],
            expected & w.s[EXEC_LO as usize],
            "class mask {mask:x}"
        );
        let expected = (0..32).fold(0, |out, lane| {
            out | ((mask >> classes[lane % 10] & 1u32) << lane)
        });
        let result = run_module(&signed, &w);
        assert_eq!(
            result.s[VCC_LO as usize],
            expected & w.s[EXEC_LO as usize],
            "negative absolute class mask {mask:x}"
        );
    }
}

#[test]
fn sdwa_class_companion_neq_is_unordered_and_flushes() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0x7c1a0ef9, 0x86060002]]))
        .unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let module = Module::parse(&spv);
    let mut w = Wave::new();
    w.v[2][..8].copy_from_slice(&[
        0, 0x80000000, 1, 0x807fffff, 0x7fc00000, 0xff800001, 0x00800000, 0xff800000,
    ]);
    w.s[EXEC_LO as usize] = 255;
    for (rhs, expected) in [(0, 0xf0), (1, 0xf0), (0x7fc00000, 0xff), (0xff800000, 0x7f)] {
        w.s[7] = rhs;
        let result = run_module(&module, &w);
        assert_eq!(result.s[VCC_LO as usize], expected, "rhs {rhs:x}");
    }
}

#[test]
fn sdwa_class_select_clears_only_the_true_source_sign() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0x02140ef9, 0x26060602]]))
        .unwrap();
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&spv);
    let module = Module::parse(&spv);
    let mut w = Wave::new();
    let bits = [
        0x80000000, 0x80000001, 0x807fffff, 0xff812345, 0xffc54321, 0xff800000, 0xbf800000,
        0x00000001,
    ];
    w.v[2] = std::array::from_fn(|lane| bits[lane % 8]);
    w.v[7] = std::array::from_fn(|lane| bits[(lane + 1) % 8]);
    w.s[VCC_LO as usize] = 0x00ff00ff;
    w.s[EXEC_LO as usize] = 0x0000ffff;
    let result = run_module(&module, &w);
    for lane in 0..32 {
        let expected = match lane {
            0..8 => w.v[7][lane] & 0x7fff_ffff,
            8..16 => w.v[2][lane],
            _ => w.v[10][lane],
        };
        assert_eq!(result.v[10][lane], expected, "lane {lane}");
    }
}

#[test]
fn sdwa_half_scale_uses_mode_and_normalizes_negative_zero() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    for (op, a, b, want) in [
        (3, 4f32, 2f32, 3f32),
        (4, 2., 4., -1.),
        (3, -0., -0., 0.),
        (4, -0., 0., 0.),
        (4, -f32::MIN_POSITIVE, 0., 0.),
        (3, f32::from_bits(1), f32::MIN_POSITIVE, 0.),
        (3, f32::INFINITY, 1., f32::INFINITY),
    ] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![op << 25 | 0x140ef9, 0x0606c602]]))
            .unwrap();
        let module = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&module);
        let mut w = Wave::new();
        w.splat(2, a.to_bits());
        w.splat(7, b.to_bits());
        assert_eq!(
            run_module(&Module::parse(&module), &w).v[10],
            [want.to_bits(); 32]
        );
    }
    for (op, hi) in [
        (3, 0x06064602),
        (4, 0x06068602),
        (8, 0x0606c602),
        (3, 0x0606e602),
    ] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![op << 25 | 0x140ef9, hi]]))
            .unwrap();
        assert!(Isa::Ps5.lower(&p, &o).is_err());
    }
}

#[test]
fn ps5_sdwa_full_dword_compute_float_clamp() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    o.compute_sdwa_dx10_clamp = Some(false);
    for (opcode, control, a, b, expected) in [
        (3, 0x06062602, -0.5f32, 0.25f32, 0.0f32),
        (3, 0x06062602, 0.25, 0.5, 0.75),
        (8, 0x06062602, 2.0, 1.5, 1.0),
    ] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![opcode << 25 | 0x140ef9, control]]))
            .unwrap();
        let module = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&module);
        let mut w = Wave::new();
        w.splat(2, a.to_bits());
        w.splat(7, b.to_bits());
        assert_eq!(
            run_module(&Module::parse(&module), &w).v[10],
            [expected.to_bits(); 32]
        );
    }
    for (a, b, expected) in [
        (0x7fc0_1234, 0xffc0_5678, 0x7fc0_1234),
        (0x3f80_0000, 0xffc0_5678, 0xffc0_5678),
        (0, 0x7f80_0000, 0xffc0_0000),
    ] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![0x10140ef9, 0x06062602]]))
            .unwrap();
        let mut w = Wave::new();
        w.splat(2, a);
        w.splat(7, b);
        let module = Isa::Ps5.lower(&p, &o).unwrap();
        assert_eq!(
            run_module(&Module::parse(&module), &w).v[10],
            [expected; 32]
        );
    }
    for dx10 in [false, true] {
        o.compute_sdwa_dx10_clamp = Some(dx10);
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![0x06140ef9, 0x06062602]]))
            .unwrap();
        let mut w = Wave::new();
        w.splat(2, f32::NAN.to_bits());
        w.splat(7, 1f32.to_bits());
        let module = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&module);
        let result = run_module(&Module::parse(&module), &w).v[10];
        assert!(result.iter().all(|&v| if dx10 {
            v == 0
        } else {
            f32::from_bits(v).is_nan()
        }));
    }
    for control in [0x06062602, 0x06062702, 0x06162602] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![0x10140ef9, control]]))
            .unwrap();
        let unknown_dx10 = Options {
            compute_sdwa_dx10_clamp: None,
            ..o.clone()
        };
        assert!(Isa::Ps5.lower(&p, &unknown_dx10).is_err());
        if control != 0x06062602 {
            assert!(Isa::Ps5.lower(&p, &o).is_err());
        }
    }
}

#[test]
fn ps5_sdwa_compute_mul_abs_clamps_after_multiplication() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0x1014_0ef9, 0x2686_2604]]))
        .unwrap();
    for dx10 in [false, true] {
        o.compute_sdwa_dx10_clamp = Some(dx10);
        let module = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&module);
        let module = Module::parse(&module);
        for (a, b, unclamped_nan) in [
            (0x8000_0000, 0xbf00_0000, 0),
            (0x3f40_0000, 0x8000_0001, 0),
            (0x8080_0000, 0xbf00_0000, 0),
            (0, 0x7f80_0000, 0xffc0_0000),
            (0x7fc0_1234, 0x3f40_0000, 0x7fc0_1234),
            (0x3f40_0000, 0xff80_0012, 0x7f80_0012),
            (0x7f80_0000, 0xff80_0000, 0x3f80_0000),
            (0x3f40_0000, 0xbf00_0000, 0x3ec0_0000),
            (0xbf40_0000, 0xbf00_0000, 0),
        ] {
            let mut w = Wave::new();
            w.s[4] = a;
            w.splat(7, b);
            let is_nan = f32::from_bits(unclamped_nan).is_nan();
            let expected = if dx10 && is_nan { 0 } else { unclamped_nan };
            assert_eq!(
                run_module(&module, &w).v[10],
                [expected; 32],
                "{a:#x} {b:#x} DX10={dx10}"
            );
        }
    }
    for (opcode, control) in [
        (3, 0x2686_2604),
        (8, 0x2606_2604),
        (8, 0x3686_2604),
        (8, 0xa686_2604),
    ] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![opcode << 25 | 0x14_0ef9, control]]))
            .unwrap();
        assert!(Isa::Ps5.lower(&p, &o).is_err());
    }
    o.compute_sdwa_dx10_clamp = None;
    assert!(Isa::Ps5.lower(&p, &o).is_err());
}

#[test]
fn ps5_sdwa_compute_mul_double_scales_the_flushed_fp32_product() {
    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0x1014_0ef9, 0x0606_4602]]))
        .unwrap();
    let module = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&module);
    let module = Module::parse(&module);
    for (a, b, expected) in [
        (0xbf00_0000, 0x3f40_0000, 0xbf40_0000),
        (0x0080_0000, 0x3f00_0001, 0),
        (0x8080_0000, 0x3f00_0001, 0),
        (0x8000_0000, 0x3f80_0000, 0),
        (0x7f7f_ffff, 0x3f80_0000, 0x7f80_0000),
        (0x7f80_0000, 0, 0xffc0_0000),
        (0x7f80_0012, 0x3f80_0000, 0x7f80_0012),
        (0x7fc0_0011, 0x7f80_0012, 0x7fc0_0011),
    ] {
        let mut w = Wave::new();
        w.splat(2, a);
        w.splat(7, b);
        assert_eq!(run_module(&module, &w).v[10], [expected; 32]);
    }
    for invalid in [0x0606_6602, 0x0686_4602, 0x0616_4602, 0x0606_4702] {
        let bad = Isa::Ps5
            .decode_all(&prog(&[vec![0x1014_0ef9, invalid]]))
            .unwrap();
        assert!(Isa::Ps5.lower(&bad, &o).is_err());
    }
    for mode in [
        Options {
            ieee: true,
            ..o.clone()
        },
        Options {
            float_mode: 0xf0,
            ..o
        },
    ] {
        assert!(Isa::Ps5.lower(&p, &mode).is_err());
    }
}

#[test]
fn dpp16_scan_and_masks() {
    let mut w = Wave::new();
    w.v[10] = std::array::from_fn(|i| i as u32 + 1);
    w.s[EXEC_LO as usize] = !0x400004;
    let mut expected = w.v[10];
    let mut steps = vec![];
    for delta in [1, 2, 4, 8] {
        let prev = expected;
        for l in 0usize..32 {
            if l % 16 >= delta
                && w.s[EXEC_LO as usize] >> l & 1 != 0
                && w.s[EXEC_LO as usize] >> (l - delta) & 1 != 0
            {
                expected[l] += prev[l - delta];
            }
        }
        steps.push(vec![0x4a1414fa, 0xff01100a | (delta as u32) << 8]);
    }
    let p = Isa::Ps5.decode_all(&prog(&steps)).unwrap();
    let spv = Isa::Ps5.lower(&p, &options()).unwrap();
    spirv_val(&spv);
    let r = run_module(&Module::parse(&spv), &w);
    assert_eq!(r.v[10], expected);
    w.splat(7, 100);
    for (op, ctrl, mask) in [
        (37, 0x111, 0x3d),
        (37, 0xe4, 0xaf),
        (19, 0x1b, 0xff),
        (37, 0x11f, 0xff),
    ] {
        let r = sdwa([(op << 25) | 0x140efa, (mask << 24) | (ctrl << 8) | 10], &w);
        for l in 0usize..32 {
            let src = match ctrl {
                0xe4 => l,
                0x1b => l ^ 3,
                _ => l.wrapping_sub(ctrl as usize & 15),
            };
            let value = if src >= 32 || w.s[EXEC_LO as usize] >> src & 1 == 0 {
                0
            } else {
                w.v[10][src]
            };
            let want = if src / 16 != l / 16
                || w.s[EXEC_LO as usize] >> src & 1 == 0
                || w.s[EXEC_LO as usize] >> l & 1 == 0
                || mask >> (4 + l / 16) & 1 == 0
                || mask >> (l / 4 % 4) & 1 == 0
            {
                w.v[10][l]
            } else if op == 19 {
                value.min(100)
            } else {
                100 + value
            };
            assert_eq!(r.v[10][l], want, "lane {l} ctrl {ctrl}");
        }
    }
    for (op, want) in [(3, 5f32), (15, 2.), (16, 3.)] {
        w.splat(7, 2f32.to_bits());
        w.splat(10, 3f32.to_bits());
        let r = sdwa([(op << 25) | 0x140efa, 0xff01110a], &w);
        assert_eq!(r.v[10][1], want.to_bits());
        assert_eq!(r.v[10][0], 3f32.to_bits());
    }
    for bad in [0x10000, 0x20000, 0x100000] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vec![0x4a140efa, 0xff00000a | bad]]))
            .unwrap();
        assert!(
            Isa::Ps5
                .lower(&p, &options())
                .unwrap_err()
                .to_string()
                .contains("DPP16")
        );
    }
}

#[test]
fn dpp_relative_moves_select_before_writing() {
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xff7ebbaa;
    w.s[M0 as usize] = 2;
    w.v[2] = std::array::from_fn(|l| 100 + l as u32);
    for (src, control, xor) in [(234, 0x05397700, 7), (250, 0xff054000, 15)] {
        for (op, dst, from) in [(66, 0, 2), (67, 2, 0), (68, 0, 0)] {
            let words = [vop1(op, dst, src)[0], control | from];
            let out = sdwa(words, &w);
            assert_eq!(out.fault, 0);
            for l in 0..32 {
                let active = w.s[EXEC_LO as usize] >> l & 1 != 0;
                assert_eq!(out.v[2][l], w.v[2][if active { l ^ xor } else { l }]);
            }
            w.s[M0 as usize] = 256;
            assert_ne!(sdwa(words, &w).fault, 0);
            w.s[M0 as usize] = 2;
        }
    }
}

#[test]
fn dpp_fetch_and_bounds_match_gfx1036() {
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xff7ebbaa;
    w.v[2] = std::array::from_fn(|l| 100 + l as u32);
    w.splat(3, 13);
    for (k, (src, bits)) in [
        (233, 0x05397702),
        (234, 0x05397702),
        (250, 0x5a010102),
        (250, 0x5a0d0102),
        (250, 0xa5091302),
        (250, 0xa5051302),
    ]
    .into_iter()
    .enumerate()
    {
        let out = sdwa([vop2(37, 2, src, 3)[0], bits], &w);
        let active = |l: usize| w.s[EXEC_LO as usize] >> l & 1 != 0;
        for l in 0usize..32 {
            let from = match k {
                0 | 1 => l ^ 7,
                2 | 3 => l + 1,
                _ => l.wrapping_sub(3),
            };
            let inside = l / 16 == from / 16;
            let fetch = inside && (k % 2 == 1 || active(from));
            let selected =
                k < 2 || (bits >> (28 + l / 16) & 1 != 0 && bits >> (24 + l / 4 % 4) & 1 != 0);
            let write = active(l) && selected && (fetch || matches!(k, 0 | 1 | 3 | 4));
            let want = if write {
                13 + if fetch { w.v[2][from] } else { 0 }
            } else {
                w.v[2][l]
            };
            assert_eq!(out.v[2][l], want, "case {k} lane {l}");
        }
    }
}

#[test]
fn add_nc_clamps_unsigned_overflow() {
    let mut w = Wave::new();
    w.splat(2, u32::MAX - 2);
    w.v[7] = std::array::from_fn(|i| i as u32);
    w.s[VCC_LO as usize] = 0x5555;
    for words in [[0xd525800a, 0x02020f02], [0x4a140ef9, 0x06062602]] {
        let r = sdwa(words, &w);
        assert_eq!(r.s[VCC_LO as usize], 0x5555);
        for l in 0..32 {
            assert_eq!(r.v[10][l], w.v[2][l].saturating_add(w.v[7][l]));
        }
    }
}

#[test]
fn sdwa_subwords_and_masks() {
    let mut w = Wave::new();
    w.splat(1, 0x81828384);
    w.splat(10, 0x11223344);
    assert_eq!(sdwa([0x7e1402f9, 0x00041501], &w).v[10][0], 0x83843344);
    assert_eq!(sdwa([0x7e1402f9, 0x000a0901], &w).v[10][0], 0xffff8200);
    for (sel, v) in [0x81, 0x82, 0x83, 0x84]
        .into_iter()
        .rev()
        .chain([0x8384, 0x8182, 0x81828384])
        .enumerate()
    {
        assert_eq!(
            sdwa([0x7e1402f9, 0x601 | (sel as u32) << 16], &w).v[10][0],
            v
        );
    }
    w.s[3] = 0x4567;
    assert_eq!(sdwa([0x7e1402f9, 0x00800603], &w).v[10][0], 0x67);
    assert_eq!(sdwa([0x7e1402f9, 0x000a0601], &w).v[10][0], 0xffffff82);
    for (sel, expected) in [
        0x84, 0x8400, 0x840000, 0x84000000, 0x8384, 0x83840000, 0x81828384,
    ]
    .into_iter()
    .enumerate()
    {
        assert_eq!(
            sdwa([0x7e1402f9, 0x00060001 | (sel as u32) << 8], &w).v[10][0],
            expected
        );
    }
    w.splat(7, 0x8400);
    w.v[7][5] = 0;
    w.s[VCC_LO as usize] = 0x1234;
    let r = sdwa([0x7d840ef9, 0x01008401], &w);
    assert_eq!(r.s[4], !(1u32 << 5));
    assert_eq!(r.s[VCC_LO as usize], 0x1234);
    assert_eq!(
        sdwa([0x7da40ef9, 0x01000001], &w).s[EXEC_LO as usize],
        !(1u32 << 5)
    );
    w.splat(1, (-2f32).to_bits());
    w.splat(7, 1f32.to_bits());
    assert_eq!(
        sdwa([0x08140ef9, 0x06360601], &w).v[10][0],
        (-3f32).to_bits()
    );
    for hi in [0x00070601, 0x00060701, 0x00061e01] {
        let p = Isa::Ps5.decode_all(&prog(&[vec![0x7e1402f9, hi]])).unwrap();
        assert!(Isa::Ps5.lower(&p, &options()).is_err());
    }
}
