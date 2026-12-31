use super::{OUT, STRIDE, check, fixture, options};
use relift_gpu_amdgpu::lower::{Lower, Options, lower_ps5_wave_math};
use relift_gpu_amdgpu::{Decode, Isa};

const SOURCES: u32 = 259 | (260 << 9) | (261 << 18);
const MED: u32 = 0xd5578000;
const FMA: u32 = 0xd54b8001;
const MAD: u32 = 0xd5418002;
const MIN: u32 = 0xd5518006;
const MAX: u32 = 0xd5548007;
const ONE: u32 = 0x3f800000;
const HALF: u32 = 0x3f000000;
const Q: u32 = 0x3e800000;
const NAN: u32 = 0xffc12345;
const NEG_ZERO: u32 = 0x80000000;

/// Each row gives v3..5 followed by clamped MED3, FMA, MAD, MIN3, MAX3.
const PLAIN: &[[u32; 8]] = &[
    [HALF, ONE, Q, HALF, 0x3f400000, 0x3f400000, Q, ONE],
    [NAN, HALF, Q, Q, 0, 0, Q, HALF],
    [NAN, NAN, NAN, 0, 0, 0, 0, 0],
    [NEG_ZERO, NEG_ZERO, NEG_ZERO, 0, 0, 0, 0, 0],
    [0x807fffff, 1, NEG_ZERO, 0, 0, 0, 0, 0],
    [1, 0x7f7fffff, 0, 0, 0, 0, 0, ONE],
    [0x7f800000, 0, Q, Q, 0, 0, 0, ONE],
    [0xbf800000, ONE, Q, Q, 0, 0, 0, ONE],
    [0x40000000, 0x40400000, 0x40800000, ONE, ONE, ONE, ONE, ONE],
    [
        0x3f800001, 0x3f800001, 0xbf800002, ONE, 0x28800000, 0, 0, ONE,
    ],
];

fn exact(name: &str, words: &[u32], rows: &[[u32; 8]]) {
    for waves in [1, 2] {
        let code = options().fast_alu_audit(words, waves).unwrap();
        let (mut abi, mut want) = fixture(waves, 17);
        for (wave, input) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            let dst = &mut want[16 + wave * OUT..][..OUT];
            input[3..5].fill(0xaaaaaaaa);
            dst[11..13].fill(0xaaaaaaaa);
            for lane in (1..64).step_by(2) {
                let row = rows[(wave + lane / 2) % rows.len()];
                for (reg, value) in [3, 4, 5, 0, 1, 2, 6, 7].into_iter().zip(row) {
                    if (3..=5).contains(&reg) {
                        input[32 + reg * 66 + 2 + lane] = value;
                    }
                    dst[16 + reg * 64 + lane] = value;
                }
            }
        }
        check(&format!("{name}-{waves}"), &code, &abi, &want);
    }
}

#[test]
fn ternary_clamp() {
    let run = |name: &str, abs: u32, neg: u32, scale: u32, rows: &[[u32; 8]]| {
        let words = [MED, FMA, MAD, MIN, MAX]
            .into_iter()
            .flat_map(|op: u32| [op | (abs << 8), SOURCES | (neg << 29) | (scale << 27)])
            .collect::<Vec<_>>();
        exact(name, &words, rows);
    };
    run("plain", 0, 0, 0, PLAIN);
    let literal = [MED, FMA, MAD, MIN, MAX]
        .into_iter()
        .flat_map(|op| [op, 255 | (260 << 9) | (261 << 18), HALF])
        .collect::<Vec<_>>();
    exact(
        "literal",
        &literal,
        &[[0, ONE, Q, HALF, 0x3f400000, 0x3f400000, Q, ONE]],
    );
    run(
        "twice",
        0,
        0,
        1,
        &[[Q, HALF, Q, HALF, 0x3f400000, 0x3f400000, HALF, ONE]],
    );
    run("quad", 0, 0, 2, &[[Q, HALF, 0, ONE, HALF, HALF, 0, ONE]]);
    run(
        "half",
        0,
        0,
        3,
        &[
            [
                0x3f400000, ONE, 0x3f400000, 0x3ec00000, 0x3f400000, 0x3f400000, 0x3ec00000, HALF,
            ],
            [0x00ffffff, ONE, 0, 0, 0, 0, 0, HALF],
        ],
    );
    run(
        "sign",
        3,
        2,
        1,
        &[[0xbe800000, 0xbf000000, Q, HALF, Q, Q, 0, HALF]],
    );
}

#[test]
fn fract_results() {
    let rows = [
        (0, 0),
        (NEG_ZERO, 0),
        (0x807fffff, 0),
        (1, 0),
        (0x80800000, 0x3f7fffff),
        (0x00800000, 0x00800000),
        (0xbf400000, Q),
        (0x3fc00000, HALF),
        (0x7f800000, 0xffc00000),
        (0xff800000, 0xffc00000),
        (0x7f800001, 0x7f800001),
        (NAN, NAN),
    ]
    .map(|(x, y)| [x, 0xbf400000, 0, y, y, Q, HALF, Q]);
    let words = [
        0x7e004103, 0xd5a00001, 259, 0x7e0440ff, Q, 0xd5a00006, 255, 0x3fc00000, 0x7e0e4104,
    ];
    exact("fract", &words, &rows);
}

#[test]
fn fract_guards() {
    let mut o = options();
    let p = Isa::Ps5
        .decode_all(&[0x7e060280, 0x7e004103, 0xbf810000])
        .unwrap();
    assert!(Isa::Ps5.lower(&p, &o).is_err());
    for key in [None, Some(false)] {
        o.compute_sdwa_dx10_clamp = key;
        let error = lower_ps5_wave_math(&p, &o, false).unwrap_err();
        assert!(error.to_string().contains("FRACT requires"), "{error}");
    }
    o.compute_sdwa_dx10_clamp = Some(true);
    lower_ps5_wave_math(&p, &o, false).unwrap();
    for (bits, control, reason) in [
        (1 << 8, 0, "ABS"),
        (1 << 11, 0, "OP_SEL"),
        (1 << 15, 0, "CLAMP"),
        (0, 1 << 29, "NEG"),
        (0, 1 << 27, "OMOD"),
        (0, 1 << 9, "SRC1"),
        (0, 1 << 18, "SRC2"),
    ] {
        let error = o
            .fast_alu_audit(&[0xd5a00000 | bits, 259 | control], 1)
            .unwrap_err();
        assert!(error.to_string().contains(reason), "{error}");
    }
    let error = o.fast_alu_audit(&[0x7e0040f9, 0x00060603], 1).unwrap_err();
    assert!(error.to_string().contains("SDWA"), "{error}");
    let error = o.fast_alu_audit(&[0x7e0040fa, 0xff000103], 1).unwrap_err();
    assert!(error.to_string().contains("cross-lane"), "{error}");
}

#[test]
fn clamp_guards() {
    let mut o = options();
    o.compute_sdwa_dx10_clamp = Some(true);
    for op in [MED, FMA, MAD, MIN, MAX] {
        let program = Isa::Ps5
            .decode_all(&[0x7e060280, 0x7e080280, 0x7e0a0280, op, SOURCES, 0xbf810000])
            .unwrap();
        assert!(Isa::Ps5.lower(&program, &o).is_err());
        lower_ps5_wave_math(&program, &o, false).unwrap();
        let conflict = Options {
            dx10_clamp: Some(false),
            ..o
        };
        assert!(lower_ps5_wave_math(&program, &conflict, false).is_err());
        for key in [None, Some(false)] {
            let bad = Options {
                compute_sdwa_dx10_clamp: key,
                ..o
            };
            assert!(lower_ps5_wave_math(&program, &bad, false).is_err());
        }
        let err = o.fast_alu_audit(&[op | 0x800, SOURCES], 1).unwrap_err();
        assert!(err.to_string().contains("OP_SEL"), "{err}");
    }
    let err = o
        .fast_alu_audit(&[0xd5038000, 259 | (260 << 9)], 1)
        .unwrap_err();
    assert!(err.to_string().contains("CLAMP"), "{err}");
}
