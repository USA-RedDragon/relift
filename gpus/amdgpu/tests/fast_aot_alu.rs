use relift_gpu_amdgpu::lower::Options;
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::{collections::HashMap, path::PathBuf};

#[path = "fast_aot_alu/accum.rs"]
mod accum;
#[path = "fast_aot_alu/clamp.rs"]
mod clamp;
#[path = "fast_aot_alu/compare_alias.rs"]
mod compare_alias;
#[path = "fast_aot_alu/unithalf.rs"]
mod unithalf;

const INT: &[u32] = &[
    0x80000100, 0xbfa00000, 0xbf800000, 0x4a0804f9, 0x05040602, 0x50000280, 0xbe88046a, 0x7e0c026b,
    0x020e0480, 0x7d8804f9, 0x06068a01, 0x7d840080, 0x7e180502, 0xbefe0380, 0x7e1a0502, 0xbeff0380,
    0x7e1c0502, 0xbe8f0381,
];
const FLOAT: &[u32] = &[
    0xd5410000, 0x04160903, 0x3e0a0903, 0x7e0c0cf9, 0x00040602, 0x7e0e0cf9, 0x00050602, 0x7e020f07,
];
const STRIDE: usize = 32 + 8 * 66;
const OUT: usize = 16 + 8 * 64;
const ACTIVE: [usize; 4] = [2, 31, 35, 63];

fn options() -> Options {
    let mut o = Options::compute_wave(11, [64, 1, 1], 0, 0);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.dx10_clamp = Some(true);
    o.wave64 = true;
    o
}

#[test]
fn refuses_other_owners_and_unproved_forms() {
    for (words, name) in [
        (&[0xf4000000, 0][..], "S_LOAD_DWORD"),
        (&[0xe0300000, 0], "BUFFER_LOAD_DWORD"),
        (&[0xd8000000, 0], "DS_ADD_U32"),
        (&[0xf8000000, 0], "EXP"),
        (&[0xbf900009], "S_SENDMSG"),
        (&[0xbf820000], "S_BRANCH"),
        (&[0xbf8a0000], "S_BARRIER"),
        (&[0xbf8c0000], "S_WAITCNT"),
        (&[0xf0000000, 0], "IMAGE_LOAD"),
        (&[0x0e000501], "V_MUL_LEGACY_F32"),
        (&[0x7e005d01], "V_RSQ_F32"),
        (&[0xd5410800, 0x14160903], "OP_SEL"),
        (&[0x7e0c0cf9, 0x00070602], "SDWA"),
    ] {
        let error = options().fast_alu_audit(words, 1).unwrap_err().to_string();
        assert!(error.contains(name), "{name}: {error}");
    }
}

#[test]
fn requires_proved_controls() {
    for (mode, ieee, dx10) in [
        (0xf0, false, Some(true)),
        (0xc0, true, Some(true)),
        (0xc0, false, Some(false)),
        (0xc0, false, None),
    ] {
        let mut o = options();
        o.float_mode = mode;
        o.ieee = ieee;
        o.dx10_clamp = dx10;
        let err = o.fast_alu_audit(FLOAT, 1).unwrap_err();
        assert!(err.to_string().contains("FLOAT_MODE"), "{err}");
    }
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn check(name: &str, code: &[u32], abi: &[u32], want: &[u32]) {
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([((0, 0), 0x10000), ((0, 1), 0x20000), ((0, 3), 0x30000)]),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: true,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mem = Memory {
        regions: vec![
            (0x10000, bytes(abi)),
            (0x20000, vec![0; 4]),
            (0x30000, vec![0; want.len() * 4]),
        ],
    };
    let done = run_workgroup(
        code,
        &env,
        &Memory { regions: vec![] },
        mem,
        [abi[44], 1, 1],
        1,
        2_000_000,
    )
    .unwrap();
    assert!(done.notes.is_empty(), "{name}: {:?}", done.notes);
    assert!(done.stores.iter().all(|s| s.addr >= 0x30000));
    for (k, data) in done.mem.regions[2].1.as_chunks::<4>().0.iter().enumerate() {
        let got = u32::from_le_bytes(*data);
        assert_eq!(got, want[k], "{name}: ALU scratch word {k}");
    }
    if let Some(dir) = std::env::var_os("RELIFT_ALU_FIXTURES") {
        let path = PathBuf::from(dir).join(name);
        for (ext, values) in [("spv", code), ("abi", abi), ("want", want)] {
            relift_cache::write_if_changed(&path.with_extension(ext), &bytes(values)).unwrap();
        }
    }
}

fn fixture(waves: u32, seed: u32) -> (Vec<u32>, Vec<u32>) {
    let size = 48 + waves as usize * STRIDE;
    let mut abi = vec![0; size];
    abi[42..48].copy_from_slice(&[1, size as u32, waves, 11, 0xc0, 8]);
    let mut want = vec![0; 7696];
    want[12] = waves;
    for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
        let id = n as u32;
        let key = seed + id;
        w[..10].copy_from_slice(&[
            127,
            id,
            id << 24,
            0x80000004,
            0x80000008,
            0,
            5,
            9,
            2047,
            2047,
        ]);
        w[10..21].copy_from_slice(&[0, 1, 7, 8, 9, 10, 11, 12, 13, 14, 15]);
        w[21] = key;
        w[22] = 7;
        want[2 + n] = 1;
        let dst = &mut want[16 + n * OUT..][..OUT];
        dst[0] = key;
        dst[9..13].copy_from_slice(&[5, 9, 0x80000004, 0x80000008]);
        for (v, row) in w[32..].as_chunks_mut::<66>().0.iter_mut().enumerate() {
            row[..2].fill(u32::MAX);
            for (l, x) in row[2..].iter_mut().enumerate() {
                let lane = l as u32;
                *x = match v {
                    1 if l == 31 => 0,
                    1 => u32::MAX,
                    2 => ((key + 100) << 16) | (key + lane),
                    3 => match l {
                        2 => 0x3f800001,
                        31 => 0x80000001,
                        35 => 0x00800000,
                        63 => 0x40000000,
                        _ => 0x7fc12345,
                    },
                    4 => match l {
                        2 => 0x3f7ffffe,
                        35 => 0x3f000000,
                        _ => 0x40400000,
                    },
                    5 => match l {
                        2 => 0xbf800000,
                        31 => 0x80000000,
                        35 => 0x00800000,
                        _ => 0x3f800000,
                    },
                    _ => 0xdead0000 + lane,
                };
                dst[16 + v * 64 + l] = *x;
            }
        }
    }
    (abi, want)
}

#[test]
fn carry_votes_first_lane_and_empty_exec() {
    for waves in [1, 2] {
        let code = options().fast_alu_audit(INT, waves).unwrap();
        for seed in [10, 123] {
            let (abi, mut want) = fixture(waves, seed);
            for dst in want[16..]
                .as_chunks_mut::<OUT>()
                .0
                .iter_mut()
                .take(waves as usize)
            {
                let packed = 16 + 2 * 64;
                let first = [dst[packed + 2], dst[packed + 35], dst[packed]];
                dst[0] += 7;
                dst[1..5].copy_from_slice(&[4, 8, 4, 0x80000008]);
                dst[5..8].copy_from_slice(&first);
                dst[8..14].copy_from_slice(&[1, 0x80000004, 8, 0, 0, 0]);
                for lane in ACTIVE {
                    dst[16 + lane] = if lane == 63 { u32::MAX } else { 0 };
                    let pair = dst[packed + lane];
                    dst[16 + 4 * 64 + lane] = (pair >> 16) + (pair & 65535);
                    dst[16 + 6 * 64 + lane] = 8;
                    dst[16 + 7 * 64 + lane] = if matches!(lane, 2 | 35) {
                        dst[packed + lane]
                    } else {
                        0
                    };
                }
            }
            check(&format!("int-{waves}-{seed}"), &code, &abi, &want);
        }
    }
}

#[test]
fn separate_rounding_signed_zero_flush_and_sdwa() {
    for waves in [1, 2] {
        let code = options().fast_alu_audit(FLOAT, waves).unwrap();
        let (abi, mut want) = fixture(waves, 23);
        for dst in want[16..]
            .as_chunks_mut::<OUT>()
            .0
            .iter_mut()
            .take(waves as usize)
        {
            for (lane, result) in ACTIVE
                .into_iter()
                .zip([0, 0x80000000, 0x00800000, 0x40e00000])
            {
                let packed = dst[16 + 2 * 64 + lane];
                dst[16 + lane] = result;
                dst[16 + 64 + lane] = packed >> 16;
                dst[16 + 5 * 64 + lane] = result;
                dst[16 + 6 * 64 + lane] = ((packed & 65535) as f32).to_bits();
                dst[16 + 7 * 64 + lane] = ((packed >> 16) as f32).to_bits();
            }
        }
        check(&format!("float-{waves}"), &code, &abi, &want);
        let mut nan = abi;
        nan[48 + 32 + 3 * 66 + 2 + 2] = 0x7fc12345;
        want[0] = 1 << 11;
        want[2] = 0;
        want[16..16 + OUT].fill(0);
        check(&format!("nan-{waves}"), &code, &nan, &want);
    }
}

#[test]
fn sticky_fault_precedes_register_writes() {
    for (name, word) in [("scalar", 0x80000100), ("vector", 0x7e000281)] {
        let code = options().fast_alu_audit(&[word], 1).unwrap();
        let (mut abi, mut want) = fixture(1, 29);
        abi[48 + 23] = 1;
        want[0] = 1 << 10;
        want[2] = 0;
        want[16..].fill(0);
        want[16] = 29;
        want[17] = 0xdead0002;
        check(name, &code, &abi, &want);
    }
}

#[test]
fn mix_nan_checks_only_the_active_written_half() {
    for (op, shift) in [(33, 0), (34, 16)] {
        let words = [0xcc00_0000 | op << 16, 259 | 242 << 9 | 128 << 18 | 4 << 29];
        let code = options().fast_alu_audit(&words, 1).unwrap();
        let (mut abi, mut want) = fixture(1, 23);
        let dst = 48 + 32 + 2;
        abi[dst..dst + 64].fill(0x7e017e02);
        want[32..96].fill(0x7e017e02);
        for (lane, half) in ACTIVE.into_iter().zip([0x3c00, 0x8000, 0, 0x4000]) {
            want[32 + lane] = (0x7e017e02 & !(0xffff << shift)) | half << shift;
        }
        check(&format!("mix-{op}"), &code, &abi, &want);
        want[0] = 1 << 11;
        want[2] = 0;
        want[16..].fill(0);
        for lane in [2, 63] {
            let mut nan = abi.clone();
            nan[dst + 3 * 66 + lane] = 0x7f800001;
            check(&format!("mix-{op}-nan-{lane}"), &code, &nan, &want);
        }
    }
}

const MUL: u32 = (8 << 25) | (4 << 9) | 249;
const CLAMP: u32 = 0x06062603;
const DOUBLE: u32 = 0x06064603;
const HALF: u32 = 0x0606c603;

/// Both multiplicands, half, double, quadruple, clamp. Exponent-one
/// negatives halve to minus zero, unlike negative flushed products.
const PRODUCTS: [[u32; 6]; 16] = [
    [0x00800000, 0x3f7ffffe, 0, 0, 0, 0],
    [0x80800000, 0x3f7ffffe, 0, 0, 0, 0],
    [
        0x00800000, 0x3f800000, 0, 0x01000000, 0x01800000, 0x00800000,
    ],
    [
        0x80800000, 0x3f800000, 0x80000000, 0x81000000, 0x81800000, 0,
    ],
    [
        0x00800000, 0x3f800001, 0, 0x01000001, 0x01800001, 0x00800001,
    ],
    [
        0x80800000, 0x3f800001, 0x80000000, 0x81000001, 0x81800001, 0,
    ],
    [
        0x00ffffff, 0x3f800000, 0, 0x017fffff, 0x01ffffff, 0x00ffffff,
    ],
    [
        0x80ffffff, 0x3f800000, 0x80000000, 0x817fffff, 0x81ffffff, 0,
    ],
    [
        0x01000000, 0x3f800000, 0x00800000, 0x01800000, 0x02000000, 0x01000000,
    ],
    [0x80000000, 0x3f800000, 0, 0, 0, 0],
    [0, 0xbf800000, 0, 0, 0, 0],
    [0x807fffff, 0x7f7fffff, 0, 0, 0, 0],
    [
        0x7f800000, 0x3f800000, 0x7f800000, 0x7f800000, 0x7f800000, 0x3f800000,
    ],
    [
        0xff800000, 0x3f800000, 0xff800000, 0xff800000, 0xff800000, 0,
    ],
    [
        0x7f7fffff, 0x40000000, 0x7f800000, 0x7f800000, 0x7f800000, 0x3f800000,
    ],
    [
        0x3f000000, 0x3f000000, 0x3e000000, 0x3f000000, 0x3f800000, 0x3e800000,
    ],
];

fn product_inputs(abi: &mut [u32], want: &mut [u32], lane: usize, a: u32, b: u32) {
    for (reg, value) in [(3, a), (4, b)] {
        abi[48 + 32 + reg * 66 + 2 + lane] = value;
        want[32 + reg * 64 + lane] = value;
    }
}

#[test]
fn mulmod_results() {
    let mut words = Vec::new();
    for (dst, controls) in [
        (0, HALF),
        (1, DOUBLE),
        (2, 0x06068603),
        (5, CLAMP),
        (6, HALF | 0x2000),
        (7, DOUBLE | 0x2000),
        (3, 0x0606a603),
    ] {
        words.extend([MUL | dst << 17, controls]);
    }
    let code = options().fast_alu_audit(&words, 1).unwrap();
    let (mut abi, mut want) = fixture(1, 29);
    abi[51..53].fill(0xaaaaaaaa);
    want[27..29].fill(0xaaaaaaaa);
    for lane in 0..64 {
        if lane & 1 == 0 {
            product_inputs(&mut abi, &mut want, lane, 0x80800000, 0x3f7fffff);
            continue;
        }
        let [a, b, half, double, quad, clamp] = PRODUCTS[lane / 2 % PRODUCTS.len()];
        product_inputs(&mut abi, &mut want, lane, a, b);
        let unit = |v: u32| if v >> 31 == 1 { 0 } else { v.min(0x3f800000) };
        for (reg, value) in [
            (0, half),
            (1, double),
            (2, quad),
            (5, clamp),
            (6, unit(half)),
            (7, unit(double)),
            (3, unit(quad)),
        ] {
            want[32 + reg * 64 + lane] = value;
        }
    }
    check("mulmod-results", &code, &abi, &want);
}

fn product_case(name: &str, controls: u32, lane: usize, a: u32, b: u32, result: Option<u32>) {
    let code = options().fast_alu_audit(&[MUL, controls], 1).unwrap();
    let (mut abi, mut want) = fixture(1, 29);
    for active in ACTIVE {
        product_inputs(&mut abi, &mut want, active, 0, 0);
        want[32 + active] = 0;
    }
    product_inputs(&mut abi, &mut want, lane, a, b);
    if let Some(value) = result {
        want[32 + lane] = value;
    } else {
        want[0] = 1 << 11;
        want[2] = 0;
        want[16..].fill(0);
    }
    check(&format!("mulmod-{name}"), &code, &abi, &want);
}

#[test]
fn mulmod_boundary() {
    let p = 0x00800000;
    let n = 0x80800000;
    let tie = 0x3f7fffff;
    product_case("half", HALF, 63, n, tie, Some(0));
    product_case("halfpos", HALF, 2, p, tie, Some(0));
    product_case("negative", DOUBLE, 31, n, tie, Some(0));
    product_case("positive", DOUBLE, 35, p, tie, Some(0));
    product_case("clamp", CLAMP, 2, p, tie, Some(0));
    product_case("clampneg", CLAMP, 63, n, tie, Some(0));
    product_case("both", HALF | 0x2000, 63, n, tie, Some(0));
    product_case("scaled", DOUBLE | 0x2000, 31, p, tie, Some(0));
    product_case("scaledneg", DOUBLE | 0x2000, 35, n, tie, Some(0));
    product_case(
        "nearest",
        DOUBLE,
        2,
        0x00a1e58f,
        0x3f4a6691,
        Some(0x01000000),
    );
    product_case("mid", HALF, 63, 0x80842108, 0x3f780000, Some(0x80000000));
    product_case("inner", HALF, 35, 0x8098573f, 0x3f5718bf, Some(0x80000000));
    product_case("near", DOUBLE, 2, 0x008005a9, 0x3f7ff4ae, Some(0));
    product_case("quad", 0x06068603, 63, n, tie, Some(0));
    product_case("quadclamp", 0x0606a603, 35, p, tie, Some(0));
    product_case("outer", CLAMP, 2, 0x00800801, 0x3f7feffe, Some(0));
    product_case("roundup", HALF, 2, 0x3f800001, 0x3fc00000, Some(0x3f400002));
    product_case(
        "rounddown",
        HALF,
        63,
        0x3f800003,
        0x3fc00000,
        Some(0x3f400004),
    );
    product_case("nan", HALF, 31, 0x7f800001, p, None);
    product_case("invalid", DOUBLE, 35, 0, 0xff800000, None);
    product_case("dx10", CLAMP, 63, 0xffc01234, p, Some(0));
    product_case("neg", HALF | 0x00100000, 63, p, tie, Some(0));
    product_case("abs", HALF | 0x00200000, 31, n, tie, Some(0));
    product_case("neg1", HALF | 0x10000000, 2, p, tie, Some(0));
}

/// The ballot writes two different FP32 bit patterns. Each half is a
/// uniform data operand for both Wave64 passes, not a per-lane predicate.
#[test]
fn mulsrc_exact() {
    let words = [
        0x7d840080,
        MUL | (1 << 17),
        0x0686466a,
        (MUL & !(255 << 9)) | (2 << 17) | (107 << 9),
        0x8606c603,
        MUL | (5 << 17),
        0x0686266b,
        MUL | (6 << 17),
        0x0696c66b,
        MUL | (7 << 17),
        0x2686266a,
    ];
    for waves in [1, 2] {
        let code = options().fast_alu_audit(&words, waves).unwrap();
        let (mut abi, mut want) = fixture(waves, 17);
        for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            let dst = &mut want[16 + n * OUT..][..OUT];
            let (lo, hi, twice, half) = if n == 0 {
                (0x3f000000, 0x40800000, 0x3f800000, 0x40000000)
            } else {
                (0xbf800000, 0x3e800000, 0xc0000000, 0x3e000000)
            };
            w[3..5].copy_from_slice(&[lo | 1, hi | 2]);
            dst[9..13].copy_from_slice(&[lo, hi, w[3], w[4]]);
            for lane in 0..64 {
                let bit = 1u32 << (lane % 32);
                let active = w[3 + lane / 32] & bit != 0;
                let cmp = u32::from(dst[9 + lane / 32] & bit == 0);
                for (reg, value) in [(0, cmp), (3, 0x3f800000), (4, 0x3f800000)] {
                    w[34 + reg * 66 + lane] = value;
                    dst[16 + reg * 64 + lane] = value;
                }
                if active {
                    dst[16 + 64 + lane] = twice;
                    dst[16 + 128 + lane] = half;
                    dst[16 + 5 * 64 + lane] = if n == 0 { 0x3f800000 } else { hi };
                    dst[16 + 6 * 64 + lane] = half | 0x80000000;
                    dst[16 + 7 * 64 + lane] = if n == 0 { lo } else { 0 };
                }
            }
        }
        check(&format!("mulsrc-{waves}"), &code, &abi, &want);
    }
}

#[test]
fn mulmod_refusals() {
    for (bits, why) in [
        (HALF ^ 0x100, "FAST partial NaN payload"),
        (DOUBLE ^ 0x10000, "MUL DWORD"),
        (CLAMP | 0x08000000, "MUL DWORD"),
        (HALF | 0x40000000, "MUL DWORD"),
        (HALF | 0x80800000, "MUL two scalar"),
        (0x0686c66c, "MUL scalar source"),
        (0x0686c67c, "MUL scalar source"),
        (0x0686c67e, "MUL scalar source"),
        (0x0686c6fb, "MUL scalar source"),
        (0x0686c6ff, "MUL scalar source"),
        (0x8686c66a, "MUL two scalar"),
    ] {
        let error = options().fast_alu_audit(&[MUL, bits], 1).unwrap_err();
        assert!(error.to_string().contains(why), "{error}");
    }
}

#[test]
fn mulmod_scalar_boundary() {
    let words = [MUL, 0x06864600, (MUL & !(255 << 9)) | 1 << 17, 0x8606c603];
    let code = options().fast_alu_audit(&words, 1).unwrap();
    let (mut abi, mut want) = fixture(1, 0x3f780000);
    for (lane, a, twice, half) in [
        (2, 0x80842107, 0, 0),
        (31, 0x80842108, 0x81000000, 0x80000000),
        (35, 0x00842108, 0x01000000, 0),
        (63, 0x00842107, 0, 0),
    ] {
        product_inputs(&mut abi, &mut want, lane, a, a);
        want[32 + lane] = twice;
        want[96 + lane] = half;
    }
    check("mulmod-scalar", &code, &abi, &want);
}

/// gfx1036 Wave64 c0 IEEE off DX10 on, raw authored decision wave.
/// Columns: a, b, twice, quad, half, clamp, clamped twice/quad/half,
/// half of NEG0 product, clamp of ABS0 product, twice (s0*b), half (a*s0).
/// s0 = 1.0. This is an RDNA 2 reference, not a console capture.
#[test]
fn mulmod_native() {
    let rows: Vec<[u32; 13]> = include_str!("fast_aot_alu/mulmod.tsv")
        .lines()
        .map(|line| {
            let mut fields = line.split_whitespace();
            let row =
                std::array::from_fn(|_| u32::from_str_radix(fields.next().unwrap(), 16).unwrap());
            assert!(fields.next().is_none());
            row
        })
        .collect();
    assert_eq!(rows.len(), 64);
    let primary = [
        (0, MUL, DOUBLE, 2),
        (1, MUL, 0x06068603, 3),
        (2, MUL, HALF, 4),
        (5, MUL, CLAMP, 5),
        (6, MUL, 0x06066603, 6),
        (7, MUL, 0x0606a603, 7),
        (3, MUL, 0x0606e603, 8),
    ];
    let extra = [
        (0, MUL, 0x0616c603, 9),
        (1, MUL, 0x06262603, 10),
        (2, MUL, 0x06864600, 11),
        (5, MUL & !(255 << 9), 0x8606c603, 12),
    ];
    for (name, ops) in [
        ("mulmod-primary", &primary[..]),
        ("mulmod-extra", &extra[..]),
    ] {
        let mut words = Vec::new();
        for &(dst, opcode, controls, _) in ops {
            words.extend([opcode | (dst as u32) << 17, controls]);
        }
        let code = options().fast_alu_audit(&words, 1).unwrap();
        let (mut abi, mut want) = fixture(1, 0x3f800000);
        abi[51..53].fill(u32::MAX);
        want[27..29].fill(u32::MAX);
        for (lane, row) in rows.iter().enumerate() {
            product_inputs(&mut abi, &mut want, lane, row[0], row[1]);
            for &(reg, _, _, col) in ops {
                want[32 + reg * 64 + lane] = row[col];
            }
        }
        check(name, &code, &abi, &want);
    }
}
