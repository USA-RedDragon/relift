//! Vector ALU on 32-bit integers and floats: VOP1, VOP2, VOPC and VOP3,
//! each lane against a Rust model of the instruction's page, with EXEC,
//! VCC and the scalar lane masks.

use crate::common::*;

/// gfx1036 register readbacks with FLOAT_MODE, IEEE and DX10_CLAMP clear.
#[test]
fn ps5_half_arithmetic_preserves_masked_lanes_and_sibling_words() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut o = options();
    o.float_mode = 0;
    o.ieee = false;
    o.dx10_clamp = Some(false);
    for [lo, hi, a, b, c, expected] in [
        [
            0xd5320004, 0x00022310, 0x89b47bff, 0xc12e0001, 0xf8a87bff, 0xf8a87bff,
        ],
        [
            0xd5330005, 0x00022310, 0xc2c57bff, 0xfa3f3c00, 0x31b8fc00, 0x31b87bff,
        ],
        [
            0xd5340006, 0x00022310, 0x582b8000, 0x8fa53c00, 0xc71fbc00, 0xc71f3c00,
        ],
        [
            0xd5350007, 0x00022310, 0x341b7bff, 0x6b957bff, 0xa30f7c00, 0xa30f7c00,
        ],
        [
            0xd5360008, 0x00022310, 0xf3050000, 0x2a7e7c00, 0x61f87c01, 0x61f8fe00,
        ],
        [
            0xd74b0009, 0x044a2310, 0x49e7bc00, 0x81613c00, 0xb8db7c01, 0xb8db7c01,
        ],
        [
            0xd539000a, 0x00022310, 0x3fcdfe02, 0x77467c01, 0xaec0bc00, 0xaec0fe02,
        ],
        [
            0xd53a000b, 0x00022310, 0x81af0000, 0xb9288000, 0xf0a2fe02, 0xf0a28000,
        ],
        [
            0xd751000c, 0x044a2310, 0x850d7c01, 0xbc86fe02, 0xf40083ff, 0xf4008000,
        ],
        [
            0xd754000d, 0x044a2310, 0x98c4fc12, 0xd03e8000, 0x07b73c00, 0x07b73c00,
        ],
        [
            0xd757000e, 0x044a2310, 0xe4c03c00, 0x1c3a7c00, 0x53b483ff, 0x53b43c00,
        ],
        [
            0x6e1e2310, 0x00003811, 0xabb03c00, 0xe3293c00, 0x1aa38000, 0x1aa33e08,
        ],
        [
            0x701e2310, 0x00003811, 0xabb03c00, 0xe3293c00, 0x1aa38000, 0x1aa33e08,
        ],
    ] {
        let dst = if lo >> 31 == 0 { 15 } else { lo & 255 } as usize;
        let mut w = Wave::new();
        w.s[EXEC_LO as usize] = 0x8000_0001;
        w.splat(16, a);
        w.splat(17, b);
        w.splat(18, c);
        w.splat(dst, c);
        let p = Isa::Ps5.decode_all(&prog(&[vec![lo, hi]])).unwrap();
        let binary = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&binary);
        let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
        for (lane, &result) in out.v[dst].iter().enumerate() {
            let want = if lane == 0 || lane == 31 { expected } else { c };
            assert_eq!(result, want, "{lo:08x} lane {lane}");
        }
    }
}

#[test]
fn ps5_fp64_arithmetic_matches_native_modifier_order() {
    use relift_gpu_amdgpu::lower::{Lower, LowerError};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut refused = std::collections::BTreeSet::new();
    for (opcode, mode, row, [abs, neg, scale, clamp], operands, expected) in [
        (
            0x14c,
            0,
            192,
            [0, 0, 3, 0],
            [0x001fffffffffffff, 0x3ff0000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x164,
            0,
            193,
            [0, 0, 3, 0],
            [0x001fffffffffffff, 0x0000000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x165,
            0,
            192,
            [0, 0, 3, 0],
            [0x001fffffffffffff, 0x3ff0000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x14c,
            0,
            4,
            [0, 0, 1, 0],
            [0x0010000000000000, 0x3fe0000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x14c,
            0,
            10,
            [0, 0, 3, 0],
            [0x0010000000000000, 0xbff0000000000000, 0x000fffffffffffff],
            0x8000000000000000,
        ),
        (
            0x14c,
            0,
            27,
            [0, 0, 1, 0],
            [0x8010000000000000, 0x3fe0000000000000, 0x8000000000000000],
            0x0000000000000000,
        ),
        (
            0x14c,
            32,
            46,
            [0, 0, 0, 1],
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff8000000000345],
            0x0000000000000000,
        ),
        (
            0x14c,
            16,
            46,
            [0, 0, 0, 1],
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff8000000000345],
            0x7ff8000000000123,
        ),
        (
            0x14c,
            8,
            0,
            [0, 0, 3, 0],
            [0x3ff0000000000000, 0x3ca0000000000000, 0x3ff0000000000000],
            0x3ff0000000000000,
        ),
        (
            0x14c,
            1,
            11,
            [0, 0, 2, 0],
            [0x7fefffffffffffff, 0x4000000000000000, 0x0000000000000000],
            0x7ff0000000000000,
        ),
        (
            0x14c,
            0,
            46,
            [0, 1, 0, 0],
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff8000000000345],
            0xfff0000000000123,
        ),
        (
            0x14c,
            0,
            20,
            [7, 7, 3, 1],
            [0x0000000000000000, 0x8000000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x14c,
            4,
            32,
            [7, 0, 0, 0],
            [0x8010000000000001, 0x3fe0000000000000, 0x8000000000000001],
            0x0000000000000000,
        ),
        (
            0x164,
            0,
            0,
            [0, 0, 2, 0],
            [0x3ff0000000000000, 0x3ca0000000000000, 0x3ff0000000000000],
            0x4010000000000000,
        ),
        (
            0x164,
            16,
            17,
            [0, 0, 2, 0],
            [0x7ff0000000000000, 0x3ff0000000000000, 0xfff0000000000000],
            0x7ff0000000000000,
        ),
        (
            0x164,
            2,
            21,
            [0, 0, 3, 0],
            [0x8000000000000000, 0x8000000000000000, 0x8000000000000000],
            0x0000000000000000,
        ),
        (
            0x164,
            0,
            29,
            [3, 0, 0, 0],
            [0x800fffffffffffff, 0x4000000000000000, 0x8000000000000000],
            0x4000000000000000,
        ),
        (
            0x164,
            16,
            46,
            [0, 1, 0, 0],
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff8000000000345],
            0xfff8000000000123,
        ),
        (
            0x165,
            0,
            20,
            [0, 0, 1, 0],
            [0x0000000000000000, 0x8000000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x165,
            4,
            5,
            [0, 0, 3, 0],
            [0x001fffffffffffff, 0x3fe0000000000000, 0x0000000000000000],
            0x0000000000000000,
        ),
        (
            0x165,
            8,
            5,
            [0, 0, 3, 0],
            [0x001fffffffffffff, 0x3fe0000000000000, 0x0000000000000000],
            0x0010000000000000,
        ),
        (
            0x165,
            0,
            10,
            [0, 0, 3, 0],
            [0x0010000000000000, 0xbff0000000000000, 0x000fffffffffffff],
            0x8000000000000000,
        ),
        (
            0x165,
            0,
            15,
            [3, 3, 3, 1],
            [0x7ff0000000000000, 0x0000000000000000, 0x0000000000000000],
            0xfff8000000000000,
        ),
        (
            0x165,
            0,
            28,
            [0, 1, 0, 0],
            [0x801fffffffffffff, 0x3fe0000000000000, 0x8000000000000000],
            0x0000000000000000,
        ),
    ] {
        let mut o = options();
        o.float_mode = (mode & 3) << 2 | (mode & 12) << 4;
        o.ieee = mode & 16 != 0;
        o.dx10_clamp = Some(mode & 32 != 0);
        let mut w = Wave::new();
        w.s[EXEC_LO as usize] = 1;
        for (reg, value) in [2, 4, 6].into_iter().zip(operands) {
            w.splat(reg, value as u32);
            w.splat(reg + 1, (value >> 32) as u32);
        }
        let mut sources = [258, 260, 0];
        if opcode == 0x14c {
            sources[2] = 262;
        }
        let mut word = vop3m(opcode, 2, sources, abs, neg, scale);
        word[0] |= clamp << 15;
        let program = Isa::Ps5.decode_all(&prog(&[word])).unwrap();
        match Isa::Ps5.lower(&program, &o) {
            Ok(spv) => {
                spirv_val(&spv);
                let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
                let pair = |lane| u64::from(out.v[2][lane]) | (u64::from(out.v[3][lane]) << 32);
                assert_eq!(
                    pair(0),
                    expected,
                    "{opcode:#x}, mode {mode}, row {row}, modifiers {abs}/{neg}/{scale}/{clamp}"
                );
                assert_eq!(pair(1), operands[0]);
            }
            Err(LowerError::Unsupported(why)) => {
                refused.insert((opcode, why));
            }
        }
    }
    assert!(
        refused.is_empty(),
        "FP64 arithmetic modifiers unsupported: {refused:?}"
    );
}
#[test]
fn ps5_fp64_arithmetic_matches_native_nan_and_rounding_edges() {
    use relift_gpu_amdgpu::lower::{Lower, LowerError};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut refused = std::collections::BTreeSet::new();
    for (mode, row, operands, expected) in [
        (
            0,
            0,
            [0x3ff0000000000000, 0x3ca0000000000000, 0x3ff0000000000000],
            [0x3ff0000000000000, 0x3ff0000000000000, 0x3ca0000000000000],
        ),
        (
            0,
            1,
            [0x3ff0000000000001, 0x3ca0000000000000, 0x3ff0000000000000],
            [0x3ff0000000000001, 0x3ff0000000000002, 0x3ca0000000000001],
        ),
        (
            0,
            3,
            [0x3ff0000000000001, 0x3feffffffffffffe, 0xbff0000000000000],
            [0xb970000000000000, 0x4000000000000000, 0x3ff0000000000000],
        ),
        (
            4,
            5,
            [0x001fffffffffffff, 0x3fe0000000000000, 0x0000000000000000],
            [0x0000000000000000, 0x3fe0000000000000, 0x0000000000000000],
        ),
        (
            8,
            4,
            [0x0010000000000000, 0x3fe0000000000000, 0x0000000000000000],
            [0x0008000000000000, 0x3fe0000000000000, 0x0008000000000000],
        ),
        (
            12,
            5,
            [0x001fffffffffffff, 0x3fe0000000000000, 0x0000000000000000],
            [0x0010000000000000, 0x3fe0000000000000, 0x0010000000000000],
        ),
        (
            13,
            7,
            [0x0000000000000001, 0x3fe0000000000000, 0x0000000000000000],
            [0x0000000000000001, 0x3fe0000000000001, 0x0000000000000001],
        ),
        (
            0,
            15,
            [0x7ff0000000000000, 0x0000000000000000, 0x0000000000000000],
            [0xfff8000000000000, 0x7ff0000000000000, 0xfff8000000000000],
        ),
        (
            0,
            17,
            [0x7ff0000000000000, 0x3ff0000000000000, 0xfff0000000000000],
            [0xfff8000000000000, 0x7ff0000000000000, 0x7ff0000000000000],
        ),
        (
            0,
            20,
            [0x0000000000000000, 0x8000000000000000, 0x0000000000000000],
            [0x0000000000000000, 0x0000000000000000, 0x8000000000000000],
        ),
        (
            0,
            158,
            [0x7ff0000000000000, 0x7ff0000000000123, 0xfff0000000000000],
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff0000000000123],
        ),
        (
            16,
            158,
            [0x7ff0000000000000, 0x7ff0000000000123, 0xfff0000000000000],
            [0x7ff8000000000123, 0x7ff8000000000123, 0x7ff8000000000123],
        ),
        (
            0,
            46,
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff8000000000345],
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff0000000000123],
        ),
        (
            16,
            46,
            [0x7ff0000000000123, 0x7ff0000000000123, 0x7ff8000000000345],
            [0x7ff8000000000123, 0x7ff8000000000123, 0x7ff8000000000123],
        ),
        (
            12,
            10,
            [0x0010000000000000, 0xbff0000000000000, 0x000fffffffffffff],
            [0x8000000000000001, 0xbff0000000000000, 0x8010000000000000],
        ),
        (
            2,
            1,
            [0x3ff0000000000001, 0x3ca0000000000000, 0x3ff0000000000000],
            [0x3ff0000000000000, 0x3ff0000000000001, 0x3ca0000000000001],
        ),
    ] {
        let mut o = options();
        o.float_mode = ((mode & 3) << 2) | ((mode & 12) << 4);
        o.ieee = mode & 16 != 0;
        o.dx10_clamp = Some(mode & 32 != 0);
        let mut w = Wave::new();
        w.s[EXEC_LO as usize] = 1;
        for (reg, value) in [2, 4, 6].into_iter().zip(operands) {
            w.splat(reg, value as u32);
            w.splat(reg + 1, (value >> 32) as u32);
        }
        let ops = [
            (0x14c, [258, 260, 262]),
            (0x164, [258, 260, 0]),
            (0x165, [258, 260, 0]),
        ];
        for ((opcode, sources), want) in ops.into_iter().zip(expected) {
            let word = vop3m(opcode, 2, sources, 0, 0, 0);
            let p = Isa::Ps5.decode_all(&prog(&[word])).unwrap();
            match Isa::Ps5.lower(&p, &o) {
                Ok(spv) => {
                    spirv_val(&spv);
                    let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
                    let pair = |lane| u64::from(out.v[2][lane]) | (u64::from(out.v[3][lane]) << 32);
                    assert_eq!(pair(0), want, "{opcode:#x}, native mode {mode}, row {row}");
                    assert_eq!(pair(1), operands[0]);
                }
                Err(LowerError::Unsupported(why)) => {
                    refused.insert((opcode, why));
                }
            }
        }
    }
    assert!(
        refused.is_empty(),
        "FP64 arithmetic unsupported: {refused:?}"
    );
}

#[test]
fn ps5_fp64_extrema_read_register_pairs_and_literal_high_words() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut o = options();
    o.float_mode = 0xc0;
    o.dx10_clamp = Some(false);
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 1;
    for (reg, bits) in [
        (2, 1.25f64.to_bits()),
        (4, 2.0f64.to_bits()),
        (10, 0x0123_4567_89ab_cdef),
    ] {
        w.splat(reg, bits as u32);
        w.splat(reg + 1, (bits >> 32) as u32);
    }
    for (opcode, expected) in [(0x166, 1.25f64), (0x167, 2.0)] {
        for (a, b, literal) in [
            (258, 260, None),
            (255, 260, Some(0x3ff4_0000)),
            (258, 255, Some(0x4000_0000)),
        ] {
            let mut raw = vop3m(opcode, 10, [a, b, 0], 0, 0, 0);
            raw.extend(literal);
            let p = Isa::Ps5.decode_all(&prog(&[raw])).unwrap();
            let spv = Isa::Ps5.lower(&p, &o).unwrap();
            spirv_val(&spv);
            let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
            let pair = |lane| u64::from(out.v[10][lane]) | (u64::from(out.v[11][lane]) << 32);
            assert_eq!(pair(0), expected.to_bits(), "{opcode:#x}, {a}, {b}");
            assert_eq!(pair(1), 0x0123_4567_89ab_cdef);
        }
    }
}

#[test]
fn ps5_fp64_extrema_select_exact_pairs_without_output_flushing() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut o = options();
    o.dx10_clamp = Some(false);
    for (mode, ieee, a, b, min, max) in [
        (
            0x00,
            false,
            0,
            0x8000_0000_0000_0000,
            0x8000_0000_0000_0000,
            0,
        ),
        (
            0x40,
            false,
            1,
            0x3ff0_0000_0000_0000,
            1,
            0x3ff0_0000_0000_0000,
        ),
        (
            0x00,
            false,
            1,
            0x3ff0_0000_0000_0000,
            0,
            0x3ff0_0000_0000_0000,
        ),
        (
            0xc0,
            false,
            0x7ff0_0000_0000_0123,
            0x3ff0_0000_0000_0000,
            0x3ff0_0000_0000_0000,
            0x3ff0_0000_0000_0000,
        ),
        (
            0xc0,
            true,
            0x7ff0_0000_0000_0123,
            0x3ff0_0000_0000_0000,
            0x7ff8_0000_0000_0123,
            0x7ff8_0000_0000_0123,
        ),
    ] {
        o.float_mode = mode;
        o.ieee = ieee;
        let p = Isa::Ps5
            .decode_all(&prog(&[
                vop3m(0x166, 6, [258, 260, 0], 0, 0, 0),
                vop3m(0x167, 8, [258, 260, 0], 0, 0, 0),
            ]))
            .unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        let mut w = Wave::new();
        w.s[EXEC_LO as usize] = 1;
        for (reg, bits) in [(2, a), (4, b), (6, u64::MAX), (8, u64::MAX)] {
            w.splat(reg, bits as u32);
            w.splat(reg + 1, (bits >> 32) as u32);
        }
        let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
        for (reg, bits) in [(6, min), (8, max)] {
            let pair = |lane| u64::from(out.v[reg][lane]) | (u64::from(out.v[reg + 1][lane]) << 32);
            assert_eq!(pair(0), bits);
            assert_eq!(pair(1), u64::MAX);
        }
    }
}

#[test]
fn ps5_fp64_extrema_apply_output_modifiers_in_native_order() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let sign = 1u64 << 63;
    let normal = 1u64 << 52;
    let one = 1.0f64.to_bits();
    let snan = 0x7ff0_0000_0000_0123;
    let qnan = 0x7ff8_0000_0000_0123;
    let cases = [
        (0x40, false, false, 1, 0, sign | 1, one, 0),
        (0x40, false, false, 3, 0, sign | normal, one, sign),
        (
            0x40,
            false,
            false,
            3,
            0,
            sign | (normal * 2 - 1),
            one,
            sign | normal,
        ),
        (0x44, false, false, 3, 0, sign | (normal * 2 - 1), one, sign),
        (0x80, false, false, 3, 0, sign | normal, one, sign | normal),
        (0x40, false, false, 3, 1, sign | normal, one, 0),
        (0x40, true, false, 1, 1, snan, one, qnan),
        (0x40, true, true, 1, 1, snan, one, 0),
    ];
    for (mode, ieee, dx10, omod, clamp, a, b, expected) in cases {
        let mut o = options();
        o.float_mode = mode;
        o.ieee = ieee;
        o.dx10_clamp = Some(dx10);
        let mut raw = vop3m(0x166, 2, [258, 260, 0], 0, 0, omod);
        raw[0] |= clamp << 15;
        let p = Isa::Ps5.decode_all(&prog(&[raw])).unwrap();
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        let mut w = Wave::new();
        w.s[EXEC_LO as usize] = 1;
        for (reg, bits) in [(2, a), (4, b)] {
            w.splat(reg, bits as u32);
            w.splat(reg + 1, (bits >> 32) as u32);
        }
        let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
        let pair = |lane| u64::from(out.v[2][lane]) | (u64::from(out.v[3][lane]) << 32);
        assert_eq!(pair(0), expected, "{mode:#x} {ieee} {omod} {clamp}");
        assert_eq!(pair(1), a);
    }
}

#[test]
fn ps5_wave64_fp64_extrema_reject_unverified_uniform_sources() {
    use relift_gpu_amdgpu::lower::{Lower, LowerError, Options};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut o = Options::compute_wave(1, [64, 1, 1], 1, 0);
    o.wave64 = true;
    o.float_mode = 0x48;
    o.dx10_clamp = Some(false);
    let mut admitted = Vec::new();
    for (opcode, name) in [(0x166, "V_MIN_F64"), (0x167, "V_MAX_F64")] {
        for (a, b, literal) in [
            (4, 260, None),
            (258, 242, None),
            (255, 260, Some(0x3ff4_0000)),
        ] {
            let mut raw = vop3m(opcode, 10, [a, b, 0], 0, 0, 1);
            raw.extend(literal);
            let p = Isa::Ps5.decode_all(&prog(&[raw])).unwrap();
            match Isa::Ps5.lower(&p, &o) {
                Ok(_) => admitted.push((opcode, a, b)),
                Err(LowerError::Unsupported(why)) => assert_eq!(
                    why,
                    format!("{name} (unverified wave64 FP64 extrema uniform source)")
                ),
            }
        }
        let p = Isa::Ps5
            .decode_all(&prog(&[vop3m(opcode, 10, [258, 260, 0], 0, 0, 1)]))
            .unwrap();
        spirv_val(&Isa::Ps5.lower(&p, &o).unwrap());
    }
    assert!(
        admitted.is_empty(),
        "unverified uniform wave64 forms: {admitted:?}"
    );
}

#[test]
fn ps5_double_conversions_read_both_words_before_writing() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xaaaa_ffff;
    let literal = 0xbffc_0000u32;
    for (op, input, register, constant) in [
        (3, (-3.75f64).to_bits(), 0xffff_fffd, 0xffff_ffff),
        (21, 4294967296f64.to_bits(), 0xffff_ffff, 0),
        (15, 0x3ff0_0000_1000_0000, 0x3f80_0000, 0xbfe0_0000),
        (
            4,
            0xffff_ffff,
            (-1.0f64).to_bits(),
            f64::from(literal as i32).to_bits(),
        ),
        (
            22,
            0xffff_ffff,
            4294967295f64.to_bits(),
            f64::from(literal).to_bits(),
        ),
        (
            16,
            1,
            0x36a0_0000_0000_0000,
            f64::from(f32::from_bits(literal)).to_bits(),
        ),
    ] {
        w.splat(2, input as u32);
        w.splat(3, (input >> 32) as u32);
        for (src, expected) in [(258, register), (255, constant)] {
            for wide in [false, true] {
                let mut words = if wide {
                    vop3m(op + 384, 2, [src, 0, 0], 0, 0, 0)
                } else {
                    vec![0x7e04_0000 | op << 9 | src]
                };
                if src == 255 {
                    words.push(literal);
                }
                let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
                let binary = Isa::Ps5.lower(&p, &options()).unwrap();
                spirv_val(&binary);
                let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
                for lane in 0..32 {
                    let active = w.s[EXEC_LO as usize] >> lane & 1 != 0;
                    let value = if active { expected } else { input };
                    let pair = if matches!(op, 3 | 15 | 21) {
                        (input & !0xffff_ffff) | (value & 0xffff_ffff)
                    } else {
                        value
                    };
                    assert_eq!(out.v[2][lane], pair as u32);
                    assert_eq!(out.v[3][lane], (pair >> 32) as u32);
                }
            }
        }
    }
}

#[test]
fn ps5_double_round_and_split_cover_register_pairs_and_literals() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xff7e_bbaa;
    w.splat(2, 1);
    w.splat(3, 0x3ff8_0000);
    for (op, register, literal) in [
        (23, 1.0f64.to_bits(), (-1.0f64).to_bits()),
        (24, 2.0f64.to_bits(), (-1.0f64).to_bits()),
        (25, 2.0f64.to_bits(), (-2.0f64).to_bits()),
        (26, 1.0f64.to_bits(), (-2.0f64).to_bits()),
        (60, 1, 1),
        (61, 0.75f64.to_bits() + 1, (-0.875f64).to_bits()),
    ] {
        for (src, expected) in [(258, register), (255, literal)] {
            for wide in [false, true] {
                let mut words = if wide {
                    vop3m(op + 384, 2, [src, 0, 0], 0, 0, 0)
                } else {
                    vec![0x7e04_0000 | op << 9 | src]
                };
                if src == 255 {
                    words.push(0xbffc_0000);
                }
                let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
                let binary = Isa::Ps5.lower(&p, &options()).unwrap();
                spirv_val(&binary);
                let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
                for l in 0..32 {
                    let active = w.s[EXEC_LO as usize] >> l & 1 != 0;
                    let low = if active { expected as u32 } else { 1 };
                    let high = if active && op != 60 {
                        (expected >> 32) as u32
                    } else {
                        0x3ff8_0000
                    };
                    assert_eq!((out.v[2][l], out.v[3][l]), (low, high));
                }
            }
        }
    }
}

#[test]
fn ps5_round_half_preserves_the_other_word() {
    use relift_gpu_amdgpu::lower::{Lower, Options, lower_ps5_live_v1};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xff7e_bbaa;
    w.splat(2, 0x4100_be00);
    for (op, lo, hi) in [
        (475, 0xc000, 0x4000),
        (476, 0xbc00, 0x4200),
        (477, 0xbc00, 0x4000),
        (478, 0xc000, 0x4000),
    ] {
        for (src, expected) in [(258, lo), (255, hi)] {
            let result = 0x4100_0000 | expected;
            let mut words = vop3m(op, 2, [src, 0, 0], 0, 0, 0);
            if src == 255 {
                words.push(0xabcd_4100);
            }
            let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
            let binary = Isa::Ps5.lower(&p, &options()).unwrap();
            spirv_val(&binary);
            let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
            for l in 0..32 {
                let active = w.s[EXEC_LO as usize] >> l & 1 != 0;
                assert_eq!(out.v[2][l], if active { result } else { w.v[2][l] });
            }
            let o = Options::compute_wave(8, [32, 1, 1], 0, 0);
            spirv_val(&lower_ps5_live_v1(&p, &o).unwrap());
        }
    }
}

#[test]
fn ps5_half_rounding_observes_input_denorms_and_ieee() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 1;
    w.splat(2, 0x8001);
    w.splat(3, 0x7c01);
    let p = Isa::Ps5
        .decode_all(&prog(&[
            vop3m(475, 4, [258, 0, 0], 0, 0, 0),
            vop3m(478, 5, [259, 0, 0], 0, 0, 0),
        ]))
        .unwrap();
    for mode in [0, 0x40] {
        for ieee in [false, true] {
            let mut o = options();
            o.float_mode = mode;
            o.ieee = ieee;
            let binary = Isa::Ps5.lower(&p, &o).unwrap();
            let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
            assert_eq!(
                out.v[4][0] & 0xffff,
                if mode == 0 { 0x8000 } else { 0xbc00 }
            );
            assert_eq!(out.v[5][0] & 0xffff, if ieee { 0x7e01 } else { 0x7c01 });
        }
    }
}

#[test]
fn ps5_vop3_half_conversion_forms_lower() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut refused = Vec::new();
    for (op, name, packed) in [
        (0x18a, "V_CVT_F16_F32", false),
        (0x18b, "V_CVT_F32_F16", false),
        (0x1d0, "V_CVT_F16_U16", false),
        (0x1d1, "V_CVT_F16_I16", false),
        (0x1d2, "V_CVT_U16_F16", false),
        (0x1d3, "V_CVT_I16_F16", false),
        (0x1e3, "V_CVT_NORM_I16_F16", false),
        (0x1e4, "V_CVT_NORM_U16_F16", false),
        (0x312, "V_CVT_PKNORM_I16_F16", true),
        (0x313, "V_CVT_PKNORM_U16_F16", true),
    ] {
        for src in [258, 255] {
            let second = if packed { 259 } else { 0 };
            let mut words = vop3m(op, 4, [src, second, 0], 0, 0, 0);
            if src == 255 {
                words.push(0x3f80_3c00);
            }
            let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
            assert_eq!(p[0].name(), name);
            match Isa::Ps5.lower(&p, &options()) {
                Ok(binary) => spirv_val(&binary),
                Err(e) => refused.push((op, src, e)),
            }
        }
    }
    assert!(refused.is_empty(), "FP16 conversion forms: {refused:?}");
}

#[test]
fn ps5_half_conversion_expansion_omod_stops_in_fp32_output_ftz() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 1;
    w.splat(2, 0x0000_0400);
    for fp32 in [0, 0x10, 0x20, 0x30] {
        for omod in 1..=3 {
            let mut words = vop3m(0x18b, 4, [258, 0, 0], 0, 0, 0);
            words[1] |= omod << 27;
            let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
            let mut o = options();
            o.float_mode = 0xc0 | fp32;
            o.ieee = false;
            let lowered = Isa::Ps5.lower(&p, &o);
            if fp32 & 0x20 == 0 {
                let err = lowered.expect_err("output-FTZ scaling is not verified");
                assert!(
                    err.to_string()
                        .contains("unverified FP32 output-FTZ half expansion OMOD")
                );
            } else {
                let binary = lowered.unwrap();
                let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
                assert_eq!(out.v[4][0], 0x3880_0000, "fp32={fp32:x} omod={omod}");
            }
        }
    }
}

#[test]
fn ps5_half_conversion_integer_results_ignore_encoded_output_modifiers() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 15;
    w.v[2][..4].copy_from_slice(&[0x7800, 0xf800, 0x3800, 0x7c01]);
    w.v[3][..4].copy_from_slice(&[0x0400, 0x4000, 0xc000, 0xfc00]);
    w.splat(4, 0x9abc_def0);
    for op in [0x1d2, 0x1d3, 0x1e3, 0x1e4, 0x312, 0x313] {
        let second = if op >= 0x312 { 259 } else { 0 };
        let raw = vop3m(op, 4, [258, second, 0], 0, 0, 0);
        let p = Isa::Ps5
            .decode_all(&prog(std::slice::from_ref(&raw)))
            .unwrap();
        for mode in [0, 0x30, 0xc0, 0xf0] {
            let mut o = options();
            o.float_mode = mode;
            o.dx10_clamp = Some(true);
            let binary = Isa::Ps5.lower(&p, &o).unwrap();
            let plain = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
            for (clamp, omod) in [(1, 0), (0, 1), (0, 2), (0, 3), (1, 1)] {
                let mut words = raw.clone();
                words[0] |= clamp << 15;
                words[1] |= omod << 27;
                let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
                let lowered = Isa::Ps5.lower(&p, &o);
                if op >= 0x312 && omod != 0 {
                    let err = lowered.expect_err("packed output OMOD is reserved");
                    assert!(
                        err.to_string()
                            .contains("reserved half conversion modifiers")
                    );
                    continue;
                }
                let binary = lowered.unwrap();
                let modified = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
                assert_eq!(modified.v[4], plain.v[4], "{op:x} {mode:x} {clamp} {omod}");
            }
        }
    }
}

#[test]
fn ps5_half_conversion_flushes_at_the_native_normal_boundary() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 1;
    let p = Isa::Ps5
        .decode_all(&prog(&[vop3m(0x18a, 4, [258, 0, 0], 0, 0, 0)]))
        .unwrap();
    for (mode, bits, half) in [
        (0, 0x387f_e000, 0),
        (0, 0x387f_e001, 0),
        (0, 0x387f_f000, 0x0400),
        (4, 0x387f_e000, 0),
        (4, 0x387f_e001, 0x0400),
        (8, 0xb87f_e000, 0x8000),
        (8, 0xb87f_e001, 0x8400),
        (12, 0x387f_ffff, 0),
        (0x80, 0x387f_e000, 0x0400),
    ] {
        w.splat(2, bits);
        let mut o = options();
        o.float_mode = 0x30 | mode;
        let binary = Isa::Ps5.lower(&p, &o).unwrap();
        let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
        assert_eq!(
            out.v[4][0] & 0xffff,
            half,
            "mode={mode:x} source={bits:08x}"
        );
    }
}

#[test]
fn ps5_wave64_stops_unverified_half_expansion_and_integer_conversions() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{Lower, Options},
    };

    for opcode in [0x18b, 0x1d2, 0x1d3] {
        let p = Isa::Ps5
            .decode_all(&prog(&[vop3m(opcode, 4, [258, 0, 0], 0, 0, 0)]))
            .unwrap();
        let mut o = Options::compute_wave(2, [32, 1, 1], 0, 0);
        spirv_val(&Isa::Ps5.lower(&p, &o).unwrap());
        o = Options::compute_wave(2, [64, 1, 1], 0, 0);
        o.wave64 = true;
        let failure = Isa::Ps5
            .lower(&p, &o)
            .expect_err("unverified wave64 conversion");
        assert!(
            failure
                .to_string()
                .contains("unverified wave64 half conversion"),
            "{failure}"
        );
    }
}

#[test]
fn ps5_pack_half_selects_bits_before_modifiers() {
    use relift_gpu_amdgpu::lower::{Lower, Options, lower_ps5_live_v1};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xff7e_bbaa;
    w.splat(2, 0x8001_8000);
    w.splat(3, 0x7c01_7e55);
    for (sel, abs, neg, a, expected) in [
        (0, 0, 0, 242, 0x7e55_3c00),
        (1, 0, 0, 242, 0x7e55_0000),
        (0, 0, 0, 258, 0x7e55_8000),
        (3, 1, 2, 258, 0xfc01_0001),
        (2, 0, 0, 258, 0x7c01_8000),
        (1, 0, 0, 258, 0x7e55_8001),
        (0, 0, 0, 255, 0x7e55_5678),
        (3, 0, 0, 255, 0x7c01_1234),
    ] {
        let mut words = vop3m(785, 2, [a, 259, 0], abs, neg, 0);
        words[0] |= sel << 11;
        if a == 255 {
            words.push(0x1234_5678);
        }
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        let binary = Isa::Ps5.lower(&p, &options()).unwrap();
        spirv_val(&binary);
        let out = run_module(&relift_gpu_spvi::Module::parse(&binary), &w);
        for l in 0..32 {
            let active = w.s[EXEC_LO as usize] >> l & 1 != 0;
            assert_eq!(out.v[2][l], if active { expected } else { w.v[2][l] });
        }
        let o = Options::compute_wave(8, [32, 1, 1], 0, 0);
        spirv_val(&lower_ps5_live_v1(&p, &o).unwrap());
    }
}

const PINF: u32 = 0x7f80_0000;
const NINF: u32 = 0xff80_0000;
const QNAN: u32 = 0x7fc0_0000;
const SNAN: u32 = 0x7f80_0001;

/// 32 floats, one per lane: zeros, units, halves, infinities, quiet and
/// signalling NaNs, denormals, the extremes and the conversion limits.
const F: [u32; 32] = [
    0x0000_0000,
    0x8000_0000,
    0x3f80_0000,
    0xbf80_0000,
    0x3f00_0000,
    0x3fc0_0000,
    0x4020_0000,
    0xc020_0000,
    0x4040_0000,
    PINF,
    NINF,
    QNAN,
    SNAN,
    0xffc0_0000,
    0x0000_0001,
    0x807f_ffff,
    0x0080_0000,
    0x7f7f_ffff,
    0xff7f_ffff,
    0x5015_02f9,
    0xd015_02f9,
    0x4eff_ffff,
    0x4f00_0000,
    0xcf00_0000,
    0xcf00_0001,
    0x4f80_0000,
    0x4f7f_ffff,
    0x3eff_ffff,
    0xbf00_0000,
    0x3f00_0001,
    0x4049_0fdb,
    0xc049_0fdb,
];

/// 32 integers, one per lane.
const I: [u32; 32] = [
    0,
    1,
    2,
    3,
    5,
    7,
    31,
    32,
    33,
    63,
    0xff,
    0x100,
    0x7fff,
    0x8000,
    0xffff,
    0x0080_0000,
    0x00ff_ffff,
    0x0100_0000,
    0x7fff_ffff,
    0x8000_0000,
    0x8000_0001,
    0xffff_fffe,
    0xffff_ffff,
    0x1234_5678,
    0xdead_beef,
    0x0f0f_0f0f,
    0xf0f0_f0f0,
    0x0000_cccc,
    0xffff_3333,
    0x4000_0000,
    0x00ff_00ff,
    0x0807_0605,
];

fn f(x: u32) -> f32 {
    f32::from_bits(x)
}

fn rot(xs: &[u32; 32], k: usize) -> [u32; 32] {
    core::array::from_fn(|l| xs[(l + k) % 32])
}

/// Runs `code` with `v2`, `v3` and `v4` set per lane and `EXEC_LO` =
/// `exec`.
fn lanes(code: &[Vec<u32>], a: [u32; 32], b: [u32; 32], c: [u32; 32], exec: u32) -> Wave {
    let mut w = Wave::new();
    w.v[2] = a;
    w.v[3] = b;
    w.v[4] = c;
    w.s[EXEC_LO as usize] = exec;
    run(&prog(code), &w)
}

/// Whether `got` is what the page gives: the same bits, or any NaN where
/// the page computes an arithmetic NaN (its payload is not specified).
fn same_float(got: u32, want: u32) -> bool {
    got == want || (f(want).is_nan() && f(got).is_nan())
}

/// The lanes of `v[1]`: lane `l` is `want(l)` where EXEC has it and the
/// starting value otherwise.
fn check_lanes(w: &Wave, reg: usize, exec: u32, what: &str, want: impl Fn(usize) -> u32) {
    for (l, &got) in w.v[reg].iter().enumerate() {
        if exec >> l & 1 == 1 {
            assert_eq!(got, want(l), "{what} lane {l}");
        } else {
            assert_eq!(got, (reg as u32) << 16 | l as u32, "{what} lane {l} is off");
        }
    }
}

fn check_float_lanes(w: &Wave, reg: usize, what: &str, want: impl Fn(usize) -> u32) {
    for (l, &got) in w.v[reg].iter().enumerate() {
        let e = want(l);
        assert!(same_float(got, e), "{what} lane {l}: {got:#x} != {e:#x}");
    }
}

fn int_ref(name: &str, a: u32, b: u32, c: u32, lane: u32) -> u32 {
    let (ai, bi, ci) = (a as i32, b as i32, c as i32);
    let s24 = |x: u32| ((x << 8) as i32 >> 8) as i64;
    let u24 = |x: u32| u64::from(x & 0xff_ffff);
    let ab = u64::from(a) << 32 | u64::from(b);
    let bfe_s = |x: u32, off: u32, w: u32| -> u32 {
        if w == 0 {
            0
        } else if off + w < 32 {
            (((x << (32 - off - w)) as i32) >> (32 - w)) as u32
        } else {
            ((x as i32) >> off) as u32
        }
    };
    let max_u = |x: u32, y: u32| x.max(y);
    let max_i = |x: u32, y: u32| (x as i32).max(y as i32) as u32;
    let perm_byte = |sel: u32| -> u32 {
        match sel {
            13.. => 0xff,
            12 => 0,
            8..=11 => {
                let k = [1, 3, 5, 7][(sel - 8) as usize];
                (ab >> (8 * k + 7) & 1) as u32 * 0xff
            }
            _ => (ab >> (8 * sel) & 0xff) as u32,
        }
    };
    match name {
        "V_MOV_B32" => a,
        "V_NOT_B32" => !a,
        "V_BFREV_B32" => a.reverse_bits(),
        "V_FFBH_U32" => {
            if a == 0 {
                u32::MAX
            } else {
                a.leading_zeros()
            }
        }
        "V_FFBL_B32" => {
            if a == 0 {
                u32::MAX
            } else {
                a.trailing_zeros()
            }
        }
        "V_FFBH_I32" => {
            let x = if ai < 0 { !a } else { a };
            if x == 0 { u32::MAX } else { x.leading_zeros() }
        }
        "V_MUL_I32_I24" => (s24(a) * s24(b)) as u32,
        "V_MUL_HI_I32_I24" => ((s24(a) * s24(b)) >> 32) as u32,
        "V_MUL_U32_U24" => (u24(a) * u24(b)) as u32,
        "V_MUL_HI_U32_U24" => ((u24(a) * u24(b)) >> 32) as u32,
        "V_MIN_I32" => ai.min(bi) as u32,
        "V_MAX_I32" => ai.max(bi) as u32,
        "V_MIN_U32" => a.min(b),
        "V_MAX_U32" => a.max(b),
        "V_LSHRREV_B32" => b >> (a & 31),
        "V_ASHRREV_I32" => (bi >> (a & 31)) as u32,
        "V_LSHLREV_B32" => b << (a & 31),
        "V_AND_B32" => a & b,
        "V_OR_B32" => a | b,
        "V_XOR_B32" => a ^ b,
        "V_XNOR_B32" => !(a ^ b),
        "V_ADD_NC_U32" | "V_ADD_NC_I32" => a.wrapping_add(b),
        "V_SUB_NC_U32" | "V_SUB_NC_I32" => a.wrapping_sub(b),
        "V_SUBREV_NC_U32" => b.wrapping_sub(a),
        "V_MAD_I32_I24" => (s24(a) * s24(b) + i64::from(ci)) as u32,
        "V_MAD_U32_U24" => (u24(a) * u24(b) + u64::from(c)) as u32,
        "V_BFE_U32" => {
            let w = c & 31;
            (a >> (b & 31)) & ((1u64 << w) - 1) as u32
        }
        "V_BFE_I32" => bfe_s(a, b & 31, c & 31),
        "V_BFI_B32" => (a & b) | (!a & c),
        "V_ALIGNBIT_B32" => (ab >> (c & 31)) as u32,
        "V_ALIGNBYTE_B32" => (ab >> (8 * (c & 3))) as u32,
        "V_MIN3_I32" => ai.min(bi).min(ci) as u32,
        "V_MIN3_U32" => a.min(b).min(c),
        "V_MAX3_I32" => ai.max(bi).max(ci) as u32,
        "V_MAX3_U32" => a.max(b).max(c),
        "V_MED3_I32" => {
            let m = max_i(max_i(a, b), c);
            if m == a {
                max_i(b, c)
            } else if m == b {
                max_i(a, c)
            } else {
                max_i(a, b)
            }
        }
        "V_MED3_U32" => {
            let m = max_u(max_u(a, b), c);
            if m == a {
                max_u(b, c)
            } else if m == b {
                max_u(a, c)
            } else {
                max_u(a, b)
            }
        }
        "V_MUL_LO_U32" => a.wrapping_mul(b),
        "V_MUL_HI_U32" => ((u64::from(a) * u64::from(b)) >> 32) as u32,
        "V_MUL_HI_I32" => ((i64::from(ai) * i64::from(bi)) >> 32) as u32,
        "V_XOR3_B32" => a ^ b ^ c,
        "V_PERM_B32" => (0..4).fold(0, |d, k| d | perm_byte(c >> (8 * k) & 0xff) << (8 * k)),
        "V_XAD_U32" => (a ^ b).wrapping_add(c),
        "V_LSHL_ADD_U32" => (a << (b & 31)).wrapping_add(c),
        "V_ADD_LSHL_U32" => a.wrapping_add(b) << (c & 31),
        "V_BFM_B32" => (((1u64 << (a & 31)) - 1) as u32) << (b & 31),
        "V_BCNT_U32_B32" => a.count_ones().wrapping_add(b),
        "V_MBCNT_LO_U32_B32" => (a & ((1u64 << lane) - 1) as u32)
            .count_ones()
            .wrapping_add(b),
        "V_MBCNT_HI_U32_B32" => b,
        "V_ADD3_U32" => a.wrapping_add(b).wrapping_add(c),
        "V_LSHL_OR_B32" => (a << (b & 31)) | c,
        "V_AND_OR_B32" => (a & b) | c,
        "V_OR3_B32" => a | b | c,
        _ => unreachable!("{name}"),
    }
}

const VOP1_INT: [(u32, &str); 6] = [
    (1, "V_MOV_B32"),
    (55, "V_NOT_B32"),
    (56, "V_BFREV_B32"),
    (57, "V_FFBH_U32"),
    (58, "V_FFBL_B32"),
    (59, "V_FFBH_I32"),
];

const VOP2_INT: [(u32, &str); 18] = [
    (9, "V_MUL_I32_I24"),
    (10, "V_MUL_HI_I32_I24"),
    (11, "V_MUL_U32_U24"),
    (12, "V_MUL_HI_U32_U24"),
    (17, "V_MIN_I32"),
    (18, "V_MAX_I32"),
    (19, "V_MIN_U32"),
    (20, "V_MAX_U32"),
    (22, "V_LSHRREV_B32"),
    (24, "V_ASHRREV_I32"),
    (26, "V_LSHLREV_B32"),
    (27, "V_AND_B32"),
    (28, "V_OR_B32"),
    (29, "V_XOR_B32"),
    (30, "V_XNOR_B32"),
    (37, "V_ADD_NC_U32"),
    (38, "V_SUB_NC_U32"),
    (39, "V_SUBREV_NC_U32"),
];

const VOP3_INT: [(u32, &str); 33] = [
    (322, "V_MAD_I32_I24"),
    (323, "V_MAD_U32_U24"),
    (328, "V_BFE_U32"),
    (329, "V_BFE_I32"),
    (330, "V_BFI_B32"),
    (334, "V_ALIGNBIT_B32"),
    (335, "V_ALIGNBYTE_B32"),
    (338, "V_MIN3_I32"),
    (339, "V_MIN3_U32"),
    (341, "V_MAX3_I32"),
    (342, "V_MAX3_U32"),
    (344, "V_MED3_I32"),
    (345, "V_MED3_U32"),
    (361, "V_MUL_LO_U32"),
    (362, "V_MUL_HI_U32"),
    (364, "V_MUL_HI_I32"),
    (376, "V_XOR3_B32"),
    (836, "V_PERM_B32"),
    (837, "V_XAD_U32"),
    (838, "V_LSHL_ADD_U32"),
    (839, "V_ADD_LSHL_U32"),
    (867, "V_BFM_B32"),
    (868, "V_BCNT_U32_B32"),
    (869, "V_MBCNT_LO_U32_B32"),
    (870, "V_MBCNT_HI_U32_B32"),
    (877, "V_ADD3_U32"),
    (879, "V_LSHL_OR_B32"),
    (881, "V_AND_OR_B32"),
    (882, "V_OR3_B32"),
    (886, "V_SUB_NC_I32"),
    (895, "V_ADD_NC_I32"),
    (0x100 + 17, "V_MIN_I32"),
    (0x180 + 56, "V_BFREV_B32"),
];

/// Every 32-bit integer VOP1, VOP2 and VOP3 opcode, lane by lane, under
/// a partial EXEC, over rotations of the integer set.
#[test]
fn integer_ops_against_the_pages() {
    let exec = 0xf0ff_7bff;
    for k in [0, 1, 7, 13, 22] {
        let a = rot(&I, k);
        let b = rot(&I, 3 * k + 5);
        let c = rot(&I, 5 * k + 11);
        let mut code = Vec::new();
        let mut names = Vec::new();
        let mut d = 5u32;
        for (op, name) in VOP1_INT {
            code.push(vop1(op, d, v(2)));
            names.push((d, name));
            d += 1;
        }
        for (op, name) in VOP2_INT {
            code.push(vop2(op, d, v(2), 3));
            names.push((d, name));
            d += 1;
        }
        for (op, name) in VOP3_INT {
            code.push(vop3(op, d, [v(2), v(3), v(4)]));
            names.push((d, name));
            d += 1;
        }
        let w = lanes(&code, a, b, c, exec);
        for (d, name) in names {
            check_lanes(&w, d as usize, exec, name, |l| {
                int_ref(name, a[l], b[l], c[l], l as u32)
            });
        }
    }
    for (code, words) in [
        (
            vop3(836, 1, [v(2), v(3), v(4)]),
            "v_perm_b32 v1, v2, v3, v4",
        ),
        (
            vop3(870, 1, [v(2), v(3), 128]),
            "v_mbcnt_hi_u32_b32 v1, v2, v3",
        ),
    ] {
        assert_eq!(dis(&code), words);
    }
}

/// Lanes off in EXEC keep every destination, and EXEC = 0 runs nothing.
#[test]
fn exec_masks_lanes() {
    for exec in [0, 1, 0x8000_0000, 0x0000_ff0f, u32::MAX] {
        let w = lanes(
            &[vop2(37, 1, v(2), 3), vop1(1, 6, int(-3))],
            I,
            rot(&I, 1),
            I,
            exec,
        );
        check_lanes(&w, 1, exec, "add", |l| I[l].wrapping_add(I[(l + 1) % 32]));
        check_lanes(&w, 6, exec, "mov", |_| (-3i32) as u32);
    }
}

/// Scalar sources broadcast to every lane: SGPRs, inline integers and
/// floats, a literal, M0, VCC and EXEC as data, SCC.
#[test]
fn scalar_sources_in_vector_ops() {
    let mut w = Wave::new();
    w.s[0] = 1000;
    w.s[M0 as usize] = 7;
    w.s[VCC_LO as usize] = 0x55;
    w.s[EXEC_LO as usize] = u32::MAX;
    w.scc = true;
    w.v[2] = I;
    let code = prog(&[
        vop2(37, 1, 0, 2),
        vop2(37, 5, int(-16), 2),
        vop2(37, 6, M0, 2),
        vop2(37, 7, VCC_LO, 2),
        vop2(37, 8, EXEC_LO, 2),
        vop2(37, 9, SCC, 2),
        [vop2(37, 10, LIT, 2), vec![0x1000_0000]].concat(),
        vop1(1, 11, 242),
        vop1(1, 12, 248),
        [vop3(877, 13, [LIT, v(2), LIT]), vec![0x0101_0101]].concat(),
    ]);
    let w = run(&code, &w);
    for l in 0..32 {
        let x = I[l];
        assert_eq!(w.v[1][l], x.wrapping_add(1000));
        assert_eq!(w.v[5][l], x.wrapping_sub(16));
        assert_eq!(w.v[6][l], x.wrapping_add(7));
        assert_eq!(w.v[7][l], x.wrapping_add(0x55));
        assert_eq!(w.v[8][l], x.wrapping_add(u32::MAX));
        assert_eq!(w.v[9][l], x.wrapping_add(1));
        assert_eq!(w.v[10][l], x.wrapping_add(0x1000_0000));
        assert_eq!(w.v[11][l], 0x3f80_0000);
        assert_eq!(w.v[12][l], 0x3e22_f983);
        assert_eq!(w.v[13][l], x.wrapping_add(0x0202_0202));
    }
}

/// Carry-out and carry-in: V_ADD_CO_U32 and the subtracts write their
/// carry bits to an SGPR (VOP3B) and the CI forms read and write VCC; a
/// lane off in EXEC gives a zero bit, and VCC_HI is untouched in wave32.
#[test]
fn carries() {
    let exec = 0xffff_0fff;
    let a = rot(&I, 0);
    let b = rot(&I, 9);
    let vcc_in = 0xa5a5_5a5au32;
    let mut w = Wave::new();
    w.v[2] = a;
    w.v[3] = b;
    w.s[EXEC_LO as usize] = exec;
    w.s[VCC_LO as usize] = vcc_in;
    w.s[VCC_HI as usize] = 0x1234;
    w.s[30] = vcc_in;
    let code = prog(&[
        vop3b(783, 5, 20, [v(2), v(3), 0]),
        vop3b(784, 6, 21, [v(2), v(3), 0]),
        vop3b(793, 7, 22, [v(2), v(3), 0]),
        vop3b(296, 8, 23, [v(2), v(3), 30]),
        vop3b(297, 9, 24, [v(2), v(3), 30]),
        vop3b(298, 10, 25, [v(2), v(3), 30]),
        vop2(40, 11, v(2), 3),
    ]);
    let w = run(&code, &w);
    let mut masks = [0u32; 7];
    for l in 0..32 {
        let (x, y) = (u64::from(a[l]), u64::from(b[l]));
        let ci = u64::from(vcc_in >> l & 1);
        let rows = [
            ((x + y) as u32, x + y >= 1 << 32),
            ((x.wrapping_sub(y)) as u32, y > x),
            ((y.wrapping_sub(x)) as u32, x > y),
            ((x + y + ci) as u32, x + y + ci >= 1 << 32),
            ((x.wrapping_sub(y).wrapping_sub(ci)) as u32, y + ci > x),
            ((y.wrapping_sub(x).wrapping_sub(ci)) as u32, x + ci > y),
            ((x + y + ci) as u32, x + y + ci >= 1 << 32),
        ];
        for (k, (d, carry)) in rows.into_iter().enumerate() {
            let reg = 5 + k;
            if exec >> l & 1 == 1 {
                assert_eq!(w.v[reg][l], d, "row {k} lane {l}");
                masks[k] |= u32::from(carry) << l;
            } else {
                assert_eq!(w.v[reg][l], (reg as u32) << 16 | l as u32);
            }
        }
    }
    for k in 0..6 {
        assert_eq!(w.s[20 + k], masks[k], "carry mask {k}");
    }
    assert_eq!(w.s[VCC_LO as usize], masks[6]);
    assert_eq!(w.s[VCC_HI as usize], 0x1234);
    assert_eq!(
        dis(&vop3b(783, 5, 20, [v(2), v(3), 0])),
        "v_add_co_u32 v5, s20, v2, v3"
    );
}

fn icmp(op: u32, a: u32, b: u32) -> bool {
    let (ai, bi) = (a as i32, b as i32);
    match op & 7 {
        0 => false,
        1 => {
            if op & 64 != 0 {
                a < b
            } else {
                ai < bi
            }
        }
        2 => a == b,
        3 => {
            if op & 64 != 0 {
                a <= b
            } else {
                ai <= bi
            }
        }
        4 => {
            if op & 64 != 0 {
                a > b
            } else {
                ai > bi
            }
        }
        5 => a != b,
        6 => {
            if op & 64 != 0 {
                a >= b
            } else {
                ai >= bi
            }
        }
        _ => true,
    }
}

fn fcmp(k: u32, a: u32, b: u32) -> bool {
    use std::cmp::Ordering::{Equal, Greater, Less};
    let o = f(a).partial_cmp(&f(b));
    let lt = o == Some(Less);
    let eq = o == Some(Equal);
    let gt = o == Some(Greater);
    let un = o.is_none();
    match k {
        0 => false,
        1 => lt,
        2 => eq,
        3 => lt || eq,
        4 => gt,
        5 => lt || gt,
        6 => gt || eq,
        7 => !un,
        8 => un,
        9 => un || lt,
        10 => un || eq,
        11 => un || lt || eq,
        12 => un || gt,
        13 => un || lt || gt,
        14 => un || gt || eq,
        _ => true,
    }
}

/// VOPC writes VCC = EXEC & test (only VCC_LO in wave32); the VOP3 form
/// writes any SGPR; S_CBRANCH_VCCZ and VCCZ see the result.
#[test]
fn integer_compares() {
    let exec = 0x7fff_fffe;
    let a = I;
    let b = rot(&I, 4);
    for op in (128..136).chain(192..200) {
        let mut w = Wave::new();
        w.v[2] = a;
        w.v[3] = b;
        w.s[EXEC_LO as usize] = exec;
        w.s[VCC_HI as usize] = 0x77;
        let code = prog(&[
            vopc(op, v(2), 3),
            sop1(3, 40, VCCZ),
            vop3(op, 41, [v(2), v(3), 0]),
            sopp(6, 1),
            sop1(3, 42, int(1)),
        ]);
        let w = run(&code, &w);
        let want = (0..32).fold(0u32, |m, l| m | u32::from(icmp(op, a[l], b[l])) << l) & exec;
        assert_eq!(w.s[VCC_LO as usize], want, "op {op}");
        assert_eq!(w.s[VCC_HI as usize], 0x77);
        assert_eq!(w.s[41], want);
        assert_eq!(w.s[40], u32::from(want == 0));
        assert_eq!(
            w.s[42],
            u32::from(want != 0),
            "s_cbranch_vccz after op {op}"
        );
    }
}

#[test]
fn relative_moves_share_static_vgprs() {
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Options};
    let mut w = Wave::new();
    w.s[M0 as usize] = 10;
    w.s[EXEC_LO as usize] = 5;
    w.v[7] = I;
    w.splat(15, 4);
    w.splat(5, 7);
    let code = prog(&[vop1(66, 5, v(7)), vop1(67, 5, v(5)), vop1(68, 8, v(5))]);
    let out = run(&code, &w);
    for l in 0..32 {
        let active = l == 0 || l == 2;
        assert_eq!(out.v[15][l], if active { w.v[7][l] } else { 4 });
        assert_eq!(out.v[5][l], if active { w.v[7][l] } else { 7 });
        assert_eq!(out.v[18][l], if active { w.v[7][l] } else { w.v[18][l] });
    }
    w.s[M0 as usize] = 251;
    assert_ne!(run(&code, &w).fault, 0);
    let code = prog(&[
        sop1(3, M0, int(10)),
        vop1(66, 5, v(0)),
        vop1(67, 4, v(5)),
        vop2(26, 1, int(2), 0),
        global(28, 0, 1, 4, 0, 0),
    ]);
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 32],
        inputs: vec![],
        outputs: vec![],
    };
    let o = Options::compute_wave(2, [32, 1, 1], 0, 0);
    let r = run_graphics(&code, &o, &inv);
    assert_eq!(r.abi[ABI_FAULT as usize], 0);
    assert_eq!(r.mem, (0..32).collect::<Vec<_>>());
}

#[test]
fn wide_integer_masks() {
    let mut w = Wave::new();
    let exec = 0x7fff_f7ff;
    w.s[EXEC_LO as usize] = exec;
    w.s[VCC_LO as usize] = 0xaa;
    for l in 0..32 {
        w.v[2][l] = I[l];
        w.v[3][l] = I[(l + 2) % 32];
        w.v[7][l] = I[(l + 9) % 32];
        w.v[8][l] = I[(l + 7) % 32];
    }
    w.v[7][3] = w.v[2][3];
    w.v[8][3] = w.v[3][3];
    for base in [160, 176, 224, 240] {
        for n in 0..8 {
            let mut want = 0;
            for l in 0..32 {
                let value = |r: usize| u64::from(w.v[r][l]) | (u64::from(w.v[r + 1][l]) << 32);
                let a = value(2);
                let b = value(7);
                let lt = if base < 200 {
                    (a as i64) < (b as i64)
                } else {
                    a < b
                };
                let eq = a == b;
                if [false, lt, eq, lt || eq, !lt && !eq, !eq, !lt, true][n] {
                    want |= 1u32 << l;
                }
            }
            let out = run(&prog(&[vopc(base + n as u32, v(2), 7)]), &w);
            let cmpx = base & 16 != 0;
            assert_eq!(
                out.s[EXEC_LO as usize],
                if cmpx { want & exec } else { exec }
            );
            assert_eq!(
                out.s[VCC_LO as usize],
                if cmpx { 0xaa } else { want & exec }
            );
        }
    }
    w.s[4] = 1;
    w.s[5] = 2;
    w.splat(7, 1);
    w.splat(8, 2);
    let out = run(&prog(&[vop3(226, 6, [4, v(7), 0])]), &w);
    assert_eq!(out.s[6], exec);
    assert!(lower_with(&prog(&[vopc(226, v(255), 7)]), &options()).is_err());
}
#[test]
fn half_integer_arithmetic() {
    let mut w = Wave::new();
    w.v[2] = I;
    w.v[3] = rot(&I, 5);
    w.v[4] = rot(&I, 11);
    let mut refused = Vec::new();
    for op in [772, 773, 777, 778, 779, 780, 781, 782, 883, 885] {
        let code = prog(&[vop3(op, 4, [v(2), v(3), if op >= 883 { v(4) } else { 0 }])]);
        if let Err(e) = lower_with(&code, &options()) {
            refused.push(e);
            continue;
        }
        let out = run(&code, &w);
        for l in 0..32 {
            let (a, b, acc) = (w.v[2][l] as u16, w.v[3][l] as u16, w.v[4][l]);
            let (x, y) = (a as i16, b as i16);
            let low = match op {
                772 | 782 => a.wrapping_sub(b),
                773 => a.wrapping_mul(b),
                777 => a.max(b),
                778 => x.max(y) as u16,
                779 => a.min(b),
                780 => x.min(y) as u16,
                _ => a.wrapping_add(b),
            };
            let want = match op {
                883 => acc.wrapping_add(u32::from(a) * u32::from(b)),
                885 => acc.wrapping_add((i32::from(x) * i32::from(y)) as u32),
                _ => acc & 0xffff0000 | u32::from(low),
            };
            assert_eq!(out.v[4][l], want, "opcode {op} lane {l}");
        }
    }
    assert!(refused.is_empty(), "{refused:?}");
}

#[test]
fn packed_integer_conversions() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};
    let mut w = Wave::new();
    w.v[2] = I;
    w.v[3] = rot(&I, 5);
    w.s[EXEC_LO as usize] = 0x7ffefffd;
    for op in [874, 875] {
        for clamp in [0, 1] {
            let mut inst = vop3(op, 3, [v(2), v(3), 0]);
            inst[0] |= clamp << 15;
            let code = prog(&[inst]);
            let mut o = options();
            o.float_mode = 0xc0;
            let p = Isa::Ps5.decode_all(&code).unwrap();
            let shader = Isa::Ps5.lower(&p, &o).unwrap();
            spirv_val(&shader);
            let out = run_module(&relift_gpu_spvi::Module::parse(&shader), &w);
            for l in 0..32 {
                let convert = |x: u32| match op {
                    874 => x.min(65535),
                    _ => (x as i32).clamp(-32768, 32767) as u16 as u32,
                };
                let want = if w.s[EXEC_LO as usize] >> l & 1 == 0 {
                    w.v[3][l]
                } else {
                    convert(w.v[2][l]) | convert(w.v[3][l]) << 16
                };
                assert_eq!(out.v[3][l], want, "op {op} lane {l}");
            }
        }
    }
}

#[test]
fn packed_integer_clamp() {
    let mut w = Wave::new();
    w.v[2] = I;
    w.v[3] = rot(&I, 5);
    w.v[4] = rot(&I, 9);
    for op in 0..14 {
        let c = if matches!(op, 0 | 9) { v(4) << 18 } else { 0 };
        let code = prog(&[vec![0xcc00c003 | op << 16, v(2) | v(3) << 9 | c | 3 << 27]]);
        use relift_gpu_amdgpu::lower::Lower;
        use relift_gpu_amdgpu::{Decode, Isa};
        let mut o = options();
        o.float_mode = 0xc0;
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let shader = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&shader);
        let out = run_module(&relift_gpu_spvi::Module::parse(&shader), &w);
        for l in 0..32 {
            for shift in [0, 16] {
                let a = (w.v[2][l] >> shift) as u16;
                let b = (w.v[3][l] >> shift) as u16;
                let c = (w.v[4][l] >> shift) as u16;
                let (x, y) = (a as i16, b as i16);
                let want = match op {
                    0 => {
                        let sum = i32::from(x) * i32::from(y) + i32::from(c as i16);
                        sum.clamp(-32768, 32767) as u16
                    }
                    1 => a.wrapping_mul(b),
                    2 => x.saturating_add(y) as u16,
                    3 => x.saturating_sub(y) as u16,
                    4 => b.wrapping_shl(a.into()),
                    5 => b.wrapping_shr(a.into()),
                    6 => y.wrapping_shr(a.into()) as u16,
                    7 => x.max(y) as u16,
                    8 => x.min(y) as u16,
                    9 => a.saturating_mul(b).saturating_add(c),
                    10 => a.saturating_add(b),
                    11 => a.saturating_sub(b),
                    12 => a.max(b),
                    _ => a.min(b),
                };
                assert_eq!((out.v[3][l] >> shift) as u16, want, "op {op} lane {l}");
            }
        }
    }
}

#[test]
fn packed_integer_literals() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};
    let mut o = options();
    o.float_mode = 0xc0;
    for op in 0..14 {
        let mad = matches!(op, 0 | 9);
        let count = if mad { 3 } else { 2 };
        for idx in 0..count {
            let run_case = |literal| {
                let mut args = [v(2), v(3), if mad { v(4) } else { 0 }];
                if literal {
                    args[idx] = 255;
                }
                let mut inst = vec![
                    0xcc00c006 | op << 16,
                    args[0] | args[1] << 9 | args[2] << 18 | 3 << 27,
                ];
                if literal {
                    inst.push(0x80010002);
                }
                let p = Isa::Ps5.decode_all(&prog(&[inst])).unwrap();
                let shader = Isa::Ps5.lower(&p, &o).unwrap();
                spirv_val(&shader);
                let mut seed = Wave::new();
                seed.s[EXEC_LO as usize] = 0xf5ffffff;
                seed.v[2] = I;
                seed.v[3] = rot(&I, 5);
                seed.v[4] = rot(&I, 9);
                if !literal {
                    seed.splat(2 + idx, 0x80010002);
                }
                run_module(&relift_gpu_spvi::Module::parse(&shader), &seed).v[6]
            };
            assert_eq!(run_case(true), run_case(false), "op {op} operand {idx}");
        }
    }
}

#[test]
fn packed_integer_halves() {
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0x7ffefffd;
    w.v[2] = I;
    w.v[3] = rot(&I, 5);
    w.v[4] = rot(&I, 9);
    let mut refused = Vec::new();
    for op in 0..14 {
        for (lo, hi) in [(0, 7), (3, 2), (4, 1)] {
            let mad = matches!(op, 0 | 9);
            let c = if mad { v(4) << 18 } else { 0 };
            let code = prog(&[vec![
                0xcc000003 | op << 16 | lo << 11 | (hi & 4) << 12,
                v(2) | v(3) << 9 | c | (hi & 3) << 27,
            ]]);
            if let Err(e) = lower_with(&code, &options()) {
                refused.push(e);
                continue;
            }
            let out = run(&code, &w);
            for l in 0..32 {
                let half = |sel: u32| {
                    let a = (w.v[2][l] >> ((sel & 1) * 16)) as u16;
                    let b = (w.v[3][l] >> ((sel & 2) * 8)) as u16;
                    let c = (w.v[4][l] >> ((sel & 4) * 4)) as u16;
                    match op {
                        0 | 9 => a.wrapping_mul(b).wrapping_add(c),
                        1 => a.wrapping_mul(b),
                        2 | 10 => a.wrapping_add(b),
                        3 | 11 => a.wrapping_sub(b),
                        4 => b.wrapping_shl(a.into()),
                        5 => b.wrapping_shr(a.into()),
                        6 => (b as i16).wrapping_shr(a.into()) as u16,
                        7 => (a as i16).max(b as i16) as u16,
                        8 => (a as i16).min(b as i16) as u16,
                        12 => a.max(b),
                        _ => a.min(b),
                    }
                };
                let want = if w.s[EXEC_LO as usize] >> l & 1 == 0 {
                    w.v[3][l]
                } else {
                    u32::from(half(lo)) | u32::from(half(hi)) << 16
                };
                assert_eq!(out.v[3][l], want, "op {op} lo {lo} hi {hi} lane {l}");
            }
        }
    }
    assert!(refused.is_empty(), "{refused:?}");
}

#[test]
fn half_reverse_shifts() {
    let mut w = Wave::new();
    w.v[2] = std::array::from_fn(|l| 0xabcd0000 | l as u32);
    w.v[3] = rot(&I, 5);
    let mut refused = Vec::new();
    for op in [775, 776, 788] {
        let code = prog(&[vop3(op, 3, [v(2), v(3), 0])]);
        if let Err(e) = lower_with(&code, &options()) {
            refused.push(e);
            continue;
        }
        let out = run(&code, &w);
        for l in 0..32 {
            let b = w.v[3][l] as u16;
            let shift = w.v[2][l];
            let low = match op {
                775 => b.wrapping_shr(shift),
                776 => (b as i16).wrapping_shr(shift) as u16,
                _ => b.wrapping_shl(shift),
            };
            let want = w.v[3][l] & 0xffff0000 | u32::from(low);
            assert_eq!(out.v[3][l], want, "opcode {op} lane {l}");
        }
    }
    assert!(refused.is_empty(), "{refused:?}");
}

#[test]
fn half_integer_ternary() {
    let mut w = Wave::new();
    w.v[2] = I;
    w.v[3] = rot(&I, 9);
    w.v[4] = rot(&I, 3);
    let mut refused = Vec::new();
    for op in [832, 850, 851, 853, 854, 856, 857, 862] {
        let code = prog(&[vop3(op, 4, [v(2), v(3), v(4)])]);
        if let Err(e) = lower_with(&code, &options()) {
            refused.push(e);
            continue;
        }
        let out = run(&code, &w);
        for l in 0..32 {
            let [a, b, c] = [2, 3, 4].map(|r| w.v[r][l] as u16);
            let mut u = [a, b, c];
            let mut s = u.map(|x| x as i16);
            s.sort_unstable();
            u.sort_unstable();
            let low = match op {
                850 => s[0] as u16,
                851 => u[0],
                853 => s[2] as u16,
                854 => u[2],
                856 => s[1] as u16,
                857 => u[1],
                _ => a.wrapping_mul(b).wrapping_add(c),
            };
            let want = w.v[4][l] & 0xffff0000 | u32::from(low);
            assert_eq!(out.v[4][l], want, "opcode {op} lane {l}");
        }
    }
    assert!(refused.is_empty(), "{refused:?}");
}

#[test]
fn packed_pixel_integer_math() {
    let mut w = Wave::new();
    w.v[2] = I;
    w.v[3] = I;
    w.v[3].rotate_left(5);
    w.v[4] = I;
    w.v[4].rotate_left(11);
    let mut refused = Vec::new();
    for op in [333, 346, 347, 348, 349, 369] {
        let code = prog(&[vop3(op, 4, [v(2), v(3), v(4)])]);
        if let Err(e) = lower_with(&code, &options()) {
            refused.push(e);
            continue;
        }
        let out = run(&code, &w);
        for l in 0..32 {
            let (x, y, acc) = (w.v[2][l], w.v[3][l], w.v[4][l]);
            let pairs = x.to_le_bytes().into_iter().zip(y.to_le_bytes());
            let mut avg = [0; 4];
            let mut sum = 0;
            let mut masked = 0;
            for (i, (a, b)) in pairs.enumerate() {
                let round = acc.to_le_bytes()[i] & 1;
                avg[i] = ((u16::from(a) + u16::from(b) + u16::from(round)) / 2) as u8;
                let diff = u32::from(a.abs_diff(b));
                sum += diff;
                if b != 0 {
                    masked += diff;
                }
            }
            let shorts = u32::from((x as u16).abs_diff(y as u16)) + (x >> 16).abs_diff(y >> 16);
            let want = match op {
                333 => u32::from_le_bytes(avg),
                346 => acc.wrapping_add(sum),
                347 => acc.wrapping_add(sum << 16),
                348 => acc.wrapping_add(shorts),
                349 => acc.wrapping_add(x.abs_diff(y)),
                _ => acc.wrapping_add(masked),
            };
            assert_eq!(out.v[4][l], want, "opcode {op} lane {l}");
        }
    }
    assert!(refused.is_empty(), "{refused:?}");
}

#[test]
fn swap_exchanges_only_active_lanes() {
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = 0xaaaa_aaaa;
    let out = run(&prog(&[vop1(101, 10, v(2)), vop1(101, 2, v(2))]), &w);
    for l in 0..32 {
        let (a, b) = if l % 2 == 1 { (2, 10) } else { (10, 2) };
        assert_eq!(out.v[10][l], w.v[a][l]);
        assert_eq!(out.v[2][l], w.v[b][l]);
    }
}

#[test]
fn wide_reverse_shift() {
    let mut w = Wave::new();
    w.splat(2, 0x12345678);
    w.splat(3, 0xabcdef00);
    for l in 0..32 {
        w.v[4][l] = [0, 1, 31, 32, 33, 63, 64, 127][l % 8];
    }
    for op in [767, 768, 769] {
        let out = run(&prog(&[vop3(op, 2, [v(4), v(2), 0])]), &w);
        for l in 0..32 {
            let x = 0xabcdef0012345678u64;
            let n = w.v[4][l] & 63;
            let want = match op {
                767 => x << n,
                768 => x >> n,
                _ => ((x as i64) >> n) as u64,
            };
            assert_eq!(out.v[2][l], want as u32);
            assert_eq!(out.v[3][l], (want >> 32) as u32);
        }
    }
}

/// V_CMPX writes EXEC_LO only, and the next instruction runs under it.
#[test]
fn cmpx_narrows_exec() {
    let mut w = Wave::new();
    w.v[2] = I;
    w.splat(3, 0x100);
    w.s[EXEC_LO as usize] = 0xffff_fff0;
    w.s[VCC_LO as usize] = 0x99;
    w.s[EXEC_HI as usize] = 0x5;
    let code = prog(&[
        vopc(209, v(2), 3),
        vop1(1, 6, int(9)),
        vop3(145, 0, [v(2), int(40), 0]),
        vop1(1, 7, int(10)),
        sopp(8, 1),
        sop1(3, 50, int(1)),
    ]);
    let w = run(&code, &w);
    let first = (0..32).fold(0u32, |m, l| m | u32::from(I[l] < 0x100) << l) & 0xffff_fff0;
    let second = (0..32).fold(0u32, |m, l| m | u32::from((I[l] as i32) < 40) << l) & first;
    assert_eq!(w.s[EXEC_LO as usize], second);
    assert_eq!(w.s[EXEC_HI as usize], 0x5);
    assert_eq!(w.s[VCC_LO as usize], 0x99);
    check_lanes(&w, 6, first, "after cmpx", |_| 9);
    check_lanes(&w, 7, second, "after second cmpx", |_| 10);
    assert_eq!(w.s[50], u32::from(second != 0));
}

/// The sixteen float compares and V_CMP_CLASS_F32 on NaNs, zeros,
/// infinities and denormals.
#[test]
fn float_compares_and_class() {
    for k in [0usize, 3, 11, 12, 14] {
        let a = F;
        let b = rot(&F, k);
        let mut code = Vec::new();
        for c in 0..16 {
            code.push(vop3(c, 20 + c, [v(2), v(3), 0]));
        }
        for c in 0..16 {
            code.push(vopc(c, v(2), 3));
            code.push(sop1(3, 40 + c, VCC_LO));
        }
        let w = lanes(&code, a, b, I, u32::MAX);
        for c in 0..16 {
            let want = (0..32).fold(0u32, |m, l| m | u32::from(fcmp(c, a[l], b[l])) << l);
            assert_eq!(w.s[20 + c as usize], want, "cmp {c} rot {k}");
            assert_eq!(w.s[40 + c as usize], want, "vopc {c} rot {k}");
        }
    }
    let class = |x: u32| -> u32 {
        let fx = f(x);
        let neg = x >> 31 == 1;
        let sub = x & 0x7f80_0000 == 0 && x & 0x7f_ffff != 0;
        let bit = if fx.is_nan() {
            if x & 0x40_0000 == 0 { 0 } else { 1 }
        } else if fx.is_infinite() {
            if neg { 2 } else { 9 }
        } else if fx == 0.0 {
            if neg { 5 } else { 6 }
        } else if sub {
            if neg { 4 } else { 7 }
        } else if neg {
            3
        } else {
            8
        };
        1 << bit
    };
    let masks = [
        1u32, 2, 4, 8, 16, 32, 64, 128, 256, 512, 0x3ff, 0x0a5, 0x400,
    ];
    for mask in masks {
        let mut w = Wave::new();
        w.v[2] = F;
        w.splat(3, mask);
        w.s[0] = mask;
        w.s[EXEC_LO as usize] = 0xfff7_ffff;
        let w = run(&prog(&[vop3(136, 9, [v(2), 0, 0]), vopc(136, v(2), 3)]), &w);
        let want = (0..32).fold(0u32, |m, l| m | u32::from(class(F[l]) & mask != 0) << l);
        assert_eq!(w.s[9], want & 0xfff7_ffff, "class mask {mask:#x}");
        assert_eq!(
            w.s[VCC_LO as usize],
            want & 0xfff7_ffff,
            "vopc class {mask:#x}"
        );
    }
}

/// V_CNDMASK_B32 picks by VCC (VOP2) or an SGPR mask (VOP3, with the
/// float source modifiers).
#[test]
fn cndmask() {
    let mut w = Wave::new();
    w.v[2] = F;
    w.v[3] = rot(&F, 5);
    w.s[VCC_LO as usize] = 0x0f0f_3c3c;
    w.s[8] = 0xffff_0000;
    let code = prog(&[
        vop2(1, 5, v(2), 3),
        vop3m(257, 6, [v(2), v(3), 8], 0b01, 0b10, 0),
    ]);
    let w = run(&code, &w);
    for l in 0..32 {
        let (x, y) = (F[l], F[(l + 5) % 32]);
        assert_eq!(w.v[5][l], if 0x0f0f_3c3cu32 >> l & 1 == 1 { y } else { x });
        let (mx, my) = (x & 0x7fff_ffff, y ^ 0x8000_0000);
        assert_eq!(
            w.v[6][l],
            if 0xffff_0000u32 >> l & 1 == 1 { my } else { mx }
        );
    }
}

/// Lane reads and writes: V_READFIRSTLANE_B32 (lane 0 when EXEC is
/// zero), V_READLANE_B32 and V_WRITELANE_B32 (which ignore EXEC).
#[test]
fn lane_access() {
    for exec in [0u32, 0x0000_0100, 0xf000_0000] {
        let mut w = Wave::new();
        w.v[2] = I;
        w.s[EXEC_LO as usize] = exec;
        w.s[3] = 37;
        let code = prog(&[
            vop1(2, 10, v(2)),
            vop3(386, 11, [v(2), 0, 0]),
            vop3(864, 12, [v(2), int(17), 0]),
            vop3(864, 13, [v(2), 3, 0]),
            vop3(865, 6, [int(-2), int(9), 0]),
        ]);
        let w = run(&code, &w);
        let first = if exec == 0 {
            0
        } else {
            exec.trailing_zeros() as usize
        };
        assert_eq!(w.s[10], I[first]);
        assert_eq!(w.s[11], I[first]);
        assert_eq!(w.s[12], I[17]);
        assert_eq!(w.s[13], I[5]);
        for (l, &got) in w.v[6].iter().enumerate() {
            let want = if l == 9 {
                (-2i32) as u32
            } else {
                6 << 16 | l as u32
            };
            assert_eq!(got, want);
        }
    }
}

/// The page's min and max with MODE.IEEE (`ieee`): signalling NaNs
/// quieted, a NaN loses to a number, and the zero signs ordered.
fn fminmax(max: bool, a: u32, b: u32, ieee: bool) -> u32 {
    let nan = |x: u32| f(x).is_nan();
    let snan = |x: u32| nan(x) && x & 0x40_0000 == 0;
    if ieee && snan(a) {
        return a | 0x40_0000;
    }
    if ieee && snan(b) {
        return b | 0x40_0000;
    }
    if nan(a) {
        return b;
    }
    if nan(b) {
        return a;
    }
    match (a, b, max) {
        (0, 0x8000_0000, false) | (0x8000_0000, 0, true) => return b,
        (0x8000_0000, 0, false) | (0, 0x8000_0000, true) => return a,
        _ => {}
    }
    if max {
        if ieee && f(a) >= f(b) || !ieee && f(a) > f(b) {
            a
        } else {
            b
        }
    } else if f(a) < f(b) {
        a
    } else {
        b
    }
}

fn med3(a: u32, b: u32, c: u32, ieee: bool) -> u32 {
    let mx = |x, y| fminmax(true, x, y, ieee);
    let mn = |x, y| fminmax(false, x, y, ieee);
    if f(a).is_nan() || f(b).is_nan() || f(c).is_nan() {
        return mn(mn(a, b), c);
    }
    let m = mx(mx(a, b), c);
    if f(m) == f(a) {
        mx(b, c)
    } else if f(m) == f(b) {
        mx(a, c)
    } else {
        mx(a, b)
    }
}

#[test]
fn ps5_median_flushes_signed_inputs_and_takes_the_numeric_minimum_for_nan() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut o = options();
    o.float_mode = 0xc0;
    o.ieee = false;
    o.dx10_clamp = Some(true);
    let code = prog(&[
        vop3(343, 5, [v(2), v(3), v(4)]),
        vop2(4, 6, v(2), 3),
        vop2(5, 7, v(2), 3),
    ]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    let shader = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&shader);
    let mut w = Wave::new();
    let cases = [
        [0x7fc12345, 0x40000000, 0x3f800000, 0x3f800000],
        [0x40000000, 0x7f812345, 0xbf800000, 0xbf800000],
        [0x40000000, 0x3f800000, 0x7fc12345, 0x3f800000],
        [0xbf800000, 0x007fffff, 0x3f800000, 0],
        [0x80000001, 0xbf800000, 0x3f800000, 0x80000000],
        [0x00000001, 0xbf800000, 0xc0000000, 0xbf800000],
        [0x80000000, 0x80000000, 0, 0x80000000],
        [0x80000000, 0, 0x80000000, 0x80000000],
        [0, 0x80000000, 0x80000000, 0x80000000],
        [0x80000000, 0, 0, 0],
        [0x80000001, 0x807fffff, 1, 0x80000000],
        [0x80779e89, 0xcba1ec7c, 0xdc7c5d90, 0xcba1ec7c],
    ];
    for (lane, [a, b, c, _]) in cases.into_iter().enumerate() {
        w.v[2][lane] = a;
        w.v[3][lane] = b;
        w.v[4][lane] = c;
    }
    let out = run_module(&relift_gpu_spvi::Module::parse(&shader), &w);
    assert_eq!(out.v[6][2], 1f32.to_bits());
    assert_eq!(out.v[7][2], (-1f32).to_bits());
    for (lane, [_, _, _, expected]) in cases.into_iter().enumerate() {
        assert_eq!(out.v[5][lane], expected, "median lane {lane}");
    }
}

fn cvt_i32(x: f32) -> u32 {
    if x.is_nan() { 0 } else { (x as i32) as u32 }
}

fn cvt_u32(x: f32) -> u32 {
    if x.is_nan() { 0 } else { x as u32 }
}

fn ldexp(x: f32, n: i32) -> u32 {
    if x.is_nan() || x.is_infinite() || x == 0.0 {
        return x.to_bits();
    }
    ((f64::from(x) * 2f64.powi(n.clamp(-400, 400))) as f32).to_bits()
}

/// The 32-bit float VOP1, VOP2 and VOP3 opcodes in IEEE mode with
/// denormals kept, lane by lane against Rust's IEEE arithmetic and the
/// pages' min, max and median.
#[test]
fn float_ops_against_the_pages() {
    for k in [1usize, 2, 5, 9, 13, 17, 23, 30] {
        let a = F;
        let b = rot(&F, k);
        let c = rot(&F, 3 * k + 1);
        let mut w = Wave::new();
        w.v[2] = a;
        w.v[3] = b;
        w.v[4] = c;
        w.v[20] = c;
        w.v[21] = c;
        w.v[22] = I;
        let code = prog(&[
            vop2(3, 5, v(2), 3),
            vop2(4, 6, v(2), 3),
            vop2(5, 7, v(2), 3),
            vop2(8, 8, v(2), 3),
            vop2(15, 9, v(2), 3),
            vop2(16, 10, v(2), 3),
            vop3(331, 11, [v(2), v(3), v(4)]),
            vop2(43, 20, v(2), 3),
            vop3(337, 12, [v(2), v(3), v(4)]),
            vop3(340, 13, [v(2), v(3), v(4)]),
            vop3(343, 14, [v(2), v(3), v(4)]),
            vop2(7, 15, v(2), 3),
            vop3(320, 16, [v(2), v(3), v(4)]),
            vop2(6, 21, v(2), 3),
            vop3(866, 17, [v(2), v(22), 0]),
            vop1(33, 23, v(2)),
            vop1(34, 24, v(2)),
            vop1(35, 25, v(2)),
            vop1(36, 26, v(2)),
            vop1(8, 27, v(2)),
            vop1(7, 28, v(2)),
            vop1(12, 29, v(2)),
            vop1(13, 30, v(2)),
            vop1(5, 31, v(22)),
            vop1(6, 32, v(22)),
            vop1(17, 33, v(22)),
            vop1(18, 34, v(22)),
            vop1(19, 35, v(22)),
            vop1(20, 36, v(22)),
            vop3(0x100 + 3, 37, [v(2), v(3), 0]),
            vop3(0x100 + 16, 38, [v(2), v(3), 0]),
        ]);
        let w = run(&code, &w);
        let ff = |fun: fn(f32, f32) -> f32| move |l: usize| fun(f(a[l]), f(b[l])).to_bits();
        check_float_lanes(&w, 5, "add", ff(|x, y| x + y));
        check_float_lanes(&w, 6, "sub", ff(|x, y| x - y));
        check_float_lanes(&w, 7, "subrev", ff(|x, y| y - x));
        check_float_lanes(&w, 8, "mul", ff(|x, y| x * y));
        check_lanes(&w, 9, u32::MAX, "min", |l| fminmax(false, a[l], b[l], true));
        check_lanes(&w, 10, u32::MAX, "max", |l| fminmax(true, a[l], b[l], true));
        let fma = |l: usize| f(a[l]).mul_add(f(b[l]), f(c[l])).to_bits();
        check_float_lanes(&w, 11, "fma", fma);
        check_float_lanes(&w, 20, "fmac", fma);
        let min3 = |l: usize| fminmax(false, fminmax(false, a[l], b[l], true), c[l], true);
        let max3 = |l: usize| fminmax(true, fminmax(true, a[l], b[l], true), c[l], true);
        for l in 0..32 {
            assert_eq!(w.v[12][l], min3(l), "min3 lane {l}");
            assert_eq!(w.v[13][l], max3(l), "max3 lane {l}");
            assert_eq!(w.v[14][l], med3(a[l], b[l], c[l], true), "med3 lane {l}");
        }
        let zero = |l: usize| f(a[l]) == 0.0 || f(b[l]) == 0.0;
        check_float_lanes(&w, 15, "mul_legacy", |l| {
            if zero(l) {
                0
            } else {
                (f(a[l]) * f(b[l])).to_bits()
            }
        });
        let fma_legacy = |l: usize| {
            if zero(l) {
                (0.0f32 + f(c[l])).to_bits()
            } else {
                fma(l)
            }
        };
        check_float_lanes(&w, 16, "fma_legacy", fma_legacy);
        check_float_lanes(&w, 21, "fmac_legacy", fma_legacy);
        check_float_lanes(&w, 17, "ldexp", |l| ldexp(f(a[l]), I[l] as i32));
        check_float_lanes(&w, 23, "trunc", |l| f(a[l]).trunc().to_bits());
        check_float_lanes(&w, 24, "ceil", |l| f(a[l]).ceil().to_bits());
        check_float_lanes(&w, 25, "rndne", |l| f(a[l]).round_ties_even().to_bits());
        check_float_lanes(&w, 26, "floor", |l| f(a[l]).floor().to_bits());
        for l in 0..32 {
            let x = f(a[l]);
            assert_eq!(w.v[27][l], cvt_i32(x), "cvt_i32 {:#x}", a[l]);
            assert_eq!(w.v[28][l], cvt_u32(x), "cvt_u32 {:#x}", a[l]);
            assert_eq!(w.v[29][l], cvt_i32((x + 0.5).floor()), "rpi {:#x}", a[l]);
            assert_eq!(w.v[30][l], cvt_i32(x.floor()), "flr {:#x}", a[l]);
            assert_eq!(w.v[31][l], (I[l] as i32 as f32).to_bits());
            assert_eq!(w.v[32][l], (I[l] as f32).to_bits());
            for byte in 0..4 {
                let want = ((I[l] >> (8 * byte) & 0xff) as f32).to_bits();
                assert_eq!(w.v[33 + byte][l], want);
            }
        }
        check_float_lanes(&w, 37, "add e64", ff(|x, y| x + y));
        check_lanes(&w, 38, u32::MAX, "max e64", |l| {
            fminmax(true, a[l], b[l], true)
        });
    }
}

/// MODE.IEEE off: min and max pass a signalling NaN's partner through.
#[test]
fn min_max_without_ieee_mode() {
    let mut o = options();
    o.ieee = false;
    let a = F;
    let b = rot(&F, 1);
    let mut w = Wave::new();
    w.v[2] = a;
    w.v[3] = b;
    let w = run_with(&prog(&[vop2(15, 5, v(2), 3), vop2(16, 6, v(2), 3)]), &w, &o);
    for l in 0..32 {
        assert_eq!(w.v[5][l], fminmax(false, a[l], b[l], false));
        assert_eq!(w.v[6][l], fminmax(true, a[l], b[l], false));
    }
}

/// VOP3 source modifiers on float operations, the literal forms
/// V_FMAMK_F32 and V_FMAAK_F32, and OMOD, which output denormals disable
/// (ISA §6.2.2).
#[test]
fn modifiers_and_literals() {
    let a = F;
    let b = rot(&F, 7);
    let c = rot(&F, 2);
    let mut w = Wave::new();
    w.v[2] = a;
    w.v[3] = b;
    w.v[4] = c;
    let k = 0x4040_0000;
    let code = prog(&[
        vop3m(0x100 + 3, 5, [v(2), v(3), 0], 0b01, 0b10, 0),
        vop3m(331, 6, [v(2), v(3), v(4)], 0b100, 0b011, 0),
        vop3m(0x100 + 3, 7, [v(2), v(3), 0], 0, 0, 1),
        vop3m(0x100 + 8, 8, [v(2), v(3), 0], 0, 0, 3),
        [vop2(44, 9, v(2), 3), vec![k]].concat(),
        [vop2(45, 10, v(2), 3), vec![k]].concat(),
        vop3m(0x180 + 1, 11, [v(2), 0, 0], 1, 1, 0),
    ]);
    let w = run(&code, &w);
    check_float_lanes(&w, 5, "add |a| + -b", |l| {
        (f(a[l] & 0x7fff_ffff) + f(b[l] ^ 0x8000_0000)).to_bits()
    });
    check_float_lanes(&w, 6, "fma -a * -b + |c|", |l| {
        f(a[l] ^ 0x8000_0000)
            .mul_add(f(b[l] ^ 0x8000_0000), f(c[l] & 0x7fff_ffff))
            .to_bits()
    });
    check_float_lanes(&w, 7, "omod ignored", |l| (f(a[l]) + f(b[l])).to_bits());
    check_float_lanes(&w, 8, "omod ignored", |l| (f(a[l]) * f(b[l])).to_bits());
    check_float_lanes(&w, 9, "fmamk", |l| f(a[l]).mul_add(f(k), f(b[l])).to_bits());
    check_float_lanes(&w, 10, "fmaak", |l| {
        f(a[l]).mul_add(f(b[l]), f(k)).to_bits()
    });
    for l in 0..32 {
        assert_eq!(w.v[11][l], a[l] | 0x8000_0000, "-|a| on v_mov");
    }
}

#[test]
fn ps5_fma_result_is_precise_even_with_a_shared_product() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};
    use relift_gpu_nv::spirv::{glsl, op};

    let code = prog(&[vop2(8, 5, v(2), 3), vop3(331, 6, [v(2), v(3), v(4)])]);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    for native in [false, true] {
        let mut o = options();
        o.float_mode = 0xc0;
        o.ieee = false;
        o.native_f32_flush = native;
        let shader = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&shader);
        let mut words = &shader[5..];
        let mut precise = Vec::new();
        let mut fused = Vec::new();
        while let Some(&head) = words.first() {
            let (i, rest) = words.split_at((head >> 16) as usize);
            words = rest;
            match head as u16 {
                op::DECORATE if i[2] == 42 => precise.push(i[1]),
                op::EXT_INST if i[4] == glsl::FMA => fused.push(i[2]),
                _ => (),
            }
        }
        assert!(!fused.is_empty());
        for id in fused {
            assert!(precise.contains(&id), "Fma %{id} lacks NoContraction");
        }
    }
}

/// The fused operations round once: (1 + 2^-12)^2 - 1 keeps the 2^-24
/// term a separate multiply rounds away, and denormal results stay.
#[test]
fn fused_and_denormal_edges() {
    let mut w = Wave::new();
    w.splat(2, 0x3f80_0800);
    w.splat(3, 0xbf80_0000);
    w.splat(4, 0x0000_0001);
    w.splat(6, 0x0000_0003);
    let w = run(
        &prog(&[
            vop3(331, 10, [v(2), v(2), v(3)]),
            vop2(3, 11, v(4), 6),
            vop2(4, 12, v(4), 4),
            vop2(8, 13, v(4), 3),
        ]),
        &w,
    );
    assert_eq!(w.v[10][0], 0x3a00_0400);
    assert_eq!(w.v[11][0], 4);
    assert_eq!(w.v[12][0], 0);
    assert_eq!(w.v[13][0], 0x8000_0001);
}
