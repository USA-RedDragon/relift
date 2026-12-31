use super::{OUT, STRIDE, check, fixture, options};
use relift_gpu_amdgpu::lower::{Lower, lower_ps5_wave_math};
use relift_gpu_amdgpu::{Decode, Isa};

const AB: u32 = 259 | (260 << 9);
const ONE: u32 = 0x3f800000;
const HALF: u32 = 0x3f000000;
const Q: u32 = 0x3e800000;
const MAC: u32 = 0xd51f8005;
const FMAC: u32 = 0xd52b8005;

/// Inputs v3, v4, v5; active result v5. Every other word must survive.
fn exact(name: &str, words: &[u32], rows: &[[u32; 4]]) {
    for waves in [1, 2] {
        let code = options().fast_alu_audit(words, waves).unwrap();
        let (mut abi, mut want) = fixture(waves, 17);
        for (wave, input) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            let dst = &mut want[16 + wave * OUT..][..OUT];
            input[3..5].fill(0xaaaaaaaa);
            dst[11..13].fill(0xaaaaaaaa);
            for lane in (1..64).step_by(2) {
                let [a, b, d, result] = rows[(wave + lane / 2) % rows.len()];
                for (reg, value) in [(3, a), (4, b), (5, d)] {
                    input[32 + reg * 66 + 2 + lane] = value;
                    dst[16 + reg * 64 + lane] = value;
                }
                dst[16 + 5 * 64 + lane] = result;
            }
        }
        check(&format!("accum-{name}-{waves}"), &code, &abi, &want);
    }
}

#[test]
fn accumulate() {
    for (name, src) in [("split", AB), ("spare", AB | (128 << 18))] {
        exact(
            name,
            &[MAC, src],
            &[
                [HALF, Q, Q, 0x3ec00000],
                [ONE, ONE, ONE, ONE],
                [0xbf800000, ONE, Q, 0],
                [0x7fc00001, HALF, ONE, 0],
                [0x7f800000, 0, ONE, 0],
                [0x80000000, ONE, 0x80000000, 0],
                [1, 0x7f7fffff, Q, Q],
                [0x3f800001, 0x3f800001, 0xbf800002, 0],
            ],
        );
    }
    exact(
        "alias",
        &[MAC, 261 | (260 << 9)],
        &[[0, HALF, HALF, 0x3f400000]],
    );
    exact(
        "literal",
        &[MAC, 255 | (260 << 9), HALF],
        &[[0, HALF, Q, HALF]],
    );
    exact(
        "sign",
        &[MAC | 256, AB | (2 << 29)],
        &[[0xbf000000, HALF, HALF, Q]],
    );
    exact(
        "half",
        &[MAC, AB | (3 << 27)],
        &[[ONE, ONE, HALF, 0x3f400000]],
    );
    exact("quad", &[MAC, AB | (2 << 27)], &[[Q, HALF, 0, HALF]]);
}

#[test]
fn scaled_results() {
    for (name, op, result) in [
        ("add", 3, 0x3ec00000),
        ("sub", 4, 0x3e000000),
        ("rev", 5, 0),
        ("mul", 8, 0x3d800000),
        ("min", 15, 0x3e000000),
        ("max", 16, Q),
    ] {
        let rows = [[HALF, Q, ONE, result]];
        exact(name, &[0xd5008005 | (op << 16), AB | (3 << 27)], &rows);
        let sdwa = [(op << 25) | 0xa08f9, 0x0606e603];
        exact(&format!("sdwa-{name}"), &sdwa, &rows);
    }
    exact(
        "tiny",
        &[0xd5088005, AB],
        &[[0x3f7fffff, 0x00800000, ONE, 0]],
    );
    exact(
        "mad",
        &[0xd5410005, AB | (261 << 18) | (2 << 27)],
        &[[Q, HALF, Q, 0x3fc00000]],
    );
    exact("rcp", &[0x7e0a54f9, 0x0016c603], &[[ONE, 0, 0, 0xbf000000]]);
    exact("fract", &[0xd5a08005, 259 | (1 << 27)], &[[Q, 0, 0, HALF]]);
    exact("sqrt", &[0x7e0a66f9, 0x00062603], &[[Q, 0, 0, HALF]]);
}

#[test]
fn negated_scaled_mad() {
    for (name, scale, neg, small, large) in [
        ("mad_half", 3u32, 5u32, 0xbe400000, 0xbf200000),
        ("mad_double", 1, 1, Q, 0xbfc00000),
    ] {
        let src = AB | (261 << 18) | (scale << 27) | (neg << 29);
        exact(
            name,
            &[0xd5410005, src],
            &[[HALF, Q, Q, small], [ONE, ONE, Q, large]],
        );
        let p = Isa::Ps5
            .decode_all(&[
                0x7e060280, 0x7e080280, 0x7e0a0280, 0xd5410005, src, 0xbf810000,
            ])
            .unwrap();
        let err = Isa::Ps5.lower(&p, &options()).unwrap_err().to_string();
        assert!(err.contains("V_MAD_F32") && err.contains("OMOD"), "{err}");
    }
}

#[test]
fn integer_outputs() {
    for (name, opcode, a, b, result) in [
        ("uadd", 771, 65535, 1, 0xffff),
        ("usub", 772, 3, 4, 0),
        ("umul", 773, 256, 256, 0xffff),
        ("iadd", 781, 32767, 1, 32767),
        ("isub", 782, 32768, 1, 32768),
    ] {
        exact(
            name,
            &[0xd4008005 | (opcode << 16), AB],
            &[[a, b, 0xabcd1234, 0xabcd0000 | result]],
        );
    }
    for (name, opcode, a, b, result) in [
        ("umad", 832, 65535, 2, 0xffff),
        ("imad", 862, 32768, 2, 0x8000),
    ] {
        exact(
            name,
            &[0xd400c005 | (opcode << 16), AB | (261 << 18)],
            &[[a, b, 0x12340001, (result << 16) | 1]],
        );
    }
    exact(
        "iadd32",
        &[0xd77f8005, AB],
        &[
            [0x7fffffff, 1, 0, 0x7fffffff],
            [0x80000000, u32::MAX, 0, 0x80000000],
            [4, 5, 0, 9],
        ],
    );
    exact(
        "isub32",
        &[0xd7768005, AB],
        &[
            [0x80000000, 1, 0, 0x80000000],
            [0x7fffffff, u32::MAX, 0, 0x7fffffff],
            [4, 5, 0, u32::MAX],
        ],
    );
    exact(
        "select",
        &[0xd7038805, AB],
        &[[0x00050000, 2, 0xabcd1234, 0xabcd0007]],
    );
    for bad in [
        [0xd703a005, AB],
        [0xd7038105, AB],
        [0xd7038005, AB | (1 << 27)],
        [0xd77f8805, AB],
    ] {
        assert!(options().fast_alu_audit(&bad, 1).is_err());
    }
}

#[test]
fn decomposition_and_vectors() {
    exact(
        "offset",
        &[0x7e0a1d03],
        &[
            [8, 0, 0, 0xbf000000],
            [7, 0, 0, 0x3ee00000],
            [0x12340004, 0, 0, Q],
        ],
    );
    exact(
        "exponent",
        &[0x7e0a7f03],
        &[
            [Q, 0, 0, u32::MAX],
            [ONE, 0, 0, 1],
            [0x7f800000, 0, 0, 0],
            [1, 0, 0, 0],
        ],
    );
    exact(
        "mantissa",
        &[0x7e0a8103],
        &[
            [Q, 0, 0, HALF],
            [0xc0400000, 0, 0, 0xbf400000],
            [0x80000001, 0, 0, 0x80000000],
        ],
    );
    exact(
        "snorm",
        &[0xd7680005, AB],
        &[[ONE, 0xbf800000, 0, 0x80017fff], [HALF, 0, 0, 0x4000]],
    );
    exact("unorm", &[0xd7690005, AB], &[[HALF, ONE, 0, 0xffff8000]]);
    for (name, opcode, result) in [
        ("face", 324, 0x40800000),
        ("s", 325, Q),
        ("t", 326, 0xbf000000),
        ("ma", 327, 0x40000000),
    ] {
        exact(
            name,
            &[0xd4000005 | (opcode << 16), AB | (261 << 18)],
            &[[Q, HALF, ONE, result]],
        );
    }
    for bad in [
        [0xd7680805, AB],
        [0xd7688005, AB],
        [0xd7680105, AB],
        [0xd7680005, AB | (1 << 29)],
        [0xd7680005, AB | (1 << 18)],
        [0xd7690005, AB | (1 << 27)],
        [0xd5448005, AB | (261 << 18)],
    ] {
        assert!(options().fast_alu_audit(&bad, 1).is_err());
    }
}

#[test]
fn snorm_does_not_enable_ordinary_compute() {
    let p = Isa::Ps5
        .decode_all(&[0x7e060280, 0x7e080280, 0xd7680005, AB, 0xbf810000])
        .unwrap();
    let mut o = options();
    o.compute_sdwa_dx10_clamp = Some(true);
    for err in [
        Isa::Ps5.lower(&p, &o).unwrap_err(),
        lower_ps5_wave_math(&p, &o, false).unwrap_err(),
    ] {
        assert!(err.to_string().contains("SNORM16 requires"), "{err}");
    }
}

#[test]
fn output_guards() {
    for (op, control, reason) in [
        (MAC | 0x800, AB, "OP_SEL"),
        (MAC | 0x400, AB, "ABS"),
        (MAC, AB | (4 << 29), "NEG"),
        (FMAC, AB, "FMAC clamp or scale"),
        (FMAC & !0x8000, AB | (1 << 27), "FMAC clamp or scale"),
        (MAC, AB | (1 << 18), "SRC2"),
        (0x060a08f9, 0x06052603, "SDWA"),
        (0x060a08f9, 0x060e2603, "SDWA"),
        (0x060a08f9, 0x86862603, "scalar"),
        (0x7e0a66f9, 0x01062603, "SDWA"),
    ] {
        let err = options().fast_alu_audit(&[op, control], 1).unwrap_err();
        assert!(err.to_string().contains(reason), "{err}");
    }
    let p = Isa::Ps5
        .decode_all(&[
            0x7e060280,
            0x7e080280,
            0x7e0a0280,
            MAC | 256,
            AB,
            0xbf810000,
        ])
        .unwrap();
    let mut o = options();
    o.compute_sdwa_dx10_clamp = Some(true);
    assert!(Isa::Ps5.lower(&p, &o).is_err());
    lower_ps5_wave_math(&p, &o, false).unwrap();
    for key in [None, Some(false)] {
        o.compute_sdwa_dx10_clamp = key;
        assert!(lower_ps5_wave_math(&p, &o, false).is_err());
    }
}
