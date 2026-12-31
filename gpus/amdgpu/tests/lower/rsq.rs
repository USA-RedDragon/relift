use super::common::{env, global, int, prog, sop2, sopp, spirv_val, v, vop1, vop2, vop3m};
use relift_gpu_amdgpu::lower::{
    ABI_FAULT, ABI_LIVE_WORDS, Lower, Options, PS5_RSQ_TABLE_WORDS, Stage, lower_ps5_live_v2,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Memory, Module, Run};
use sha2::{Digest, Sha256};
use std::path::Path;

const CASES: &[(u32, u32)] = &[
    (0x00000000, 0x7f800000),
    (0x80000000, 0xff800000),
    (0x00000001, 0x7f800000),
    (0x80000001, 0xff800000),
    (0x007fffff, 0x7f800000),
    (0x00800000, 0x5f000000),
    (0x80800000, 0xffc00000),
    (0x7f800000, 0x00000000),
    (0xff800000, 0xffc00000),
    (0x7fc01234, 0x7fc01234),
    (0x7f802345, 0x7f802345),
    (0xffc03456, 0xffc03456),
    (0x3f800000, 0x3f800000),
    (0x40000000, 0x3f3504f3),
    (0x40800000, 0x3f000000),
    (0x7f7fffff, 0x1f800000),
    (0x7030570b, 0x271a3993),
    (0x03a16b79, 0x5d63f6d1),
    (0x4ee93a41, 0x37bda6a4),
    (0x01db68be, 0x5e438829),
    (0x32b2e209, 0x45d88d17),
    (0x7c1a9d23, 0x2124b462),
    (0x35e8ca48, 0x443dd43b),
    (0x00e8ee72, 0x5ebdc57e),
];

fn options() -> Options {
    let mut o = Options::compute_wave(2, [64, 1, 1], 3, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o
}

fn kernel(op: Vec<u32>) -> Vec<u32> {
    prog(&[
        sop2(30, 4, 3, int(6)),
        sop2(16, 4, 4, 2),
        sop2(30, 4, 4, int(6)),
        vop2(28, 1, 4, 0),
        vop2(26, 1, int(2), 1),
        global(12, 2, 1, 0, 0, 0),
        sopp(12, 0),
        op,
        global(28, 0, 1, 4, 0, 0),
    ])
}

pub(super) fn payload() -> Vec<u32> {
    let text = include_str!("../../../../runtime/guests/orbis/rsq_table.inc");
    text.lines()
        .skip(1)
        .flat_map(|line| line.split_whitespace())
        .map(|word| {
            u32::from_str_radix(
                word.strip_prefix("0x").unwrap().strip_suffix("u,").unwrap(),
                16,
            )
            .unwrap()
        })
        .collect()
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|&word| word.to_le_bytes()).collect()
}

#[test]
fn ps5_rsq_generated_payload() {
    let words = payload();
    assert_eq!(words.len(), PS5_RSQ_TABLE_WORDS as usize);
    assert_eq!(
        Sha256::digest(bytes(&words))
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect::<String>(),
        "0e2dfda01804803ca8b1e5120c7dd172c3aa9e40c95b64a833df15d88840ec3b"
    );
}

fn run(spv: &[u32], input: &[u32], use_table: bool) -> Vec<u32> {
    let mut abi = vec![0; ABI_LIVE_WORDS as usize + input.len().div_ceil(4096)];
    abi[0] = 0x1000;
    abi[36] = abi[0];
    abi[ABI_LIVE_WORDS as usize..].fill(1);
    let Some(krun) = std::env::var_os("RELIFT_RSQ_KRUN") else {
        assert_eq!(input.len(), 64);
        let m = Module::parse(spv);
        let mut env = env();
        let a = 0x10000;
        let b = 0x20000;
        let t = 0x30000;
        env.uniforms.insert((0, 0), a);
        env.uniforms.insert((0, 1), b);
        let mut regions = vec![(a, bytes(&abi)), (b, bytes(input))];
        if use_table {
            env.uniforms.insert((0, 2), t);
            regions.push((t, bytes(&payload())));
        }
        let mut run = Run::new(&m, &env, Memory { regions });
        run.main();
        assert_eq!(run.mem.read(a + u64::from(ABI_FAULT) * 4, 4), 0);
        return (0..input.len() as u64)
            .map(|i| run.mem.read(b + i * 4, 4) as u32)
            .collect();
    };
    let krun = Path::new(&krun).canonicalize().unwrap();
    let dir = krun.parent().unwrap();
    let device = std::env::var("RELIFT_RSQ_DEVICE").unwrap();
    assert!(!device.is_empty());
    let write = |name: &str, words: &[u32]| {
        relift_cache::write_if_changed(&dir.join(name), &bytes(words)).unwrap();
    };
    write("rsq.spv", spv);
    write("rsq-abi.in", &abi);
    write("rsq-mem.in", input);
    let groups = if input.len() == 64 {
        "1 1 1".to_owned()
    } else {
        assert_eq!(input.len() % 4096, 0);
        format!("64 {} 1", input.len() / 4096)
    };
    let table = if use_table {
        write("rsq-table.in", &payload());
        "buf rsq-table.in\n"
    } else {
        ""
    };
    let spec = format!(
        "spv rsq.spv\ngroups {groups}\noutf rsq-abi.out {} rsq-abi.in\noutf rsq-mem.out {} rsq-mem.in\n{table}",
        abi.len() * 4,
        input.len() * 4
    );
    relift_cache::write_if_changed(&dir.join("rsq.spec"), spec.as_bytes()).unwrap();
    let status = relift_proc::command(&krun)
        .current_dir(dir)
        .args(["rsq.spec", &device, "gfx7"])
        .env_remove("KRUN_CACHE")
        .status()
        .unwrap();
    assert!(status.success(), "RSQ Vulkan runner: {status}");
    let read = |name: &str, count: usize| {
        let bytes = std::fs::read(dir.join(name)).unwrap();
        assert_eq!(bytes.len(), count * 4);
        bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect::<Vec<_>>()
    };
    assert_eq!(read("rsq-abi.out", abi.len())[ABI_FAULT as usize], 0);
    read("rsq-mem.out", input.len())
}

fn oracle_word(i: u32) -> u32 {
    const N: u32 = 1 << 23;
    const EXPONENT_ROWS: u32 = 2 * 256 * 2048;
    match i {
        i if i < 2 * N => 0x3f80_0000 + i,
        i if i < 2 * N + EXPONENT_ROWS => {
            let v = i - 2 * N;
            ((v / 2048) << 23) | ((v % 2048) << 12) | (v.wrapping_mul(2654435761) >> 20)
        }
        i => {
            let v = i - 2 * N - EXPONENT_ROWS;
            if v < 18 {
                CASES[v as usize].0
            } else {
                0x7f80_0000 | ((v & 1) << 31) | ((v & 2) << 21) | (v.wrapping_mul(2654435761) >> 12)
            }
        }
    }
}

fn sqrt_wave(code: Vec<u32>, cases: &[(u32, u32)], mutations: &[u32]) {
    let (input, expected): (Vec<_>, Vec<_>) = cases.iter().copied().cycle().take(64).unzip();
    let o = options();
    let lower = |inst, opts: &Options| {
        let p = Isa::Ps5.decode_all(&kernel(inst)).unwrap();
        lower_ps5_live_v2(&p, opts)
    };
    let spv = lower(code.clone(), &o).unwrap();
    spirv_val(&spv);
    assert_eq!(run(&spv, &input, false), expected);
    if code.len() == 2
        && let Some(dir) = std::env::var_os("RELIFT_IMAGE_SPV")
    {
        let bytes = spv
            .iter()
            .flat_map(|word| word.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&std::path::Path::new(&dir).join("scaled-sqrt.spv"), &bytes)
            .unwrap();
    }
    if code.len() == 1 {
        let copy = lower(vop1(1, 4, v(2)), &o).unwrap();
        let mut repeated = code.clone();
        repeated.extend(vop1(0x33, 4, v(4)));
        let twice = lower(repeated, &o).unwrap();
        spirv_val(&twice);
        let mut counts = [0; 256];
        let mut words = &twice[5..];
        while let Some(&word) = words.first() {
            if let Some(count) = counts.get_mut((word & 0xffff) as usize) {
                *count += 1;
            }
            words = &words[(word >> 16) as usize..];
        }
        assert_eq!((counts[54], counts[57]), (2, 2));
        eprintln!(
            "SQRT words: copy={} one={} two={}",
            copy.len(),
            spv.len(),
            twice.len()
        );
    }
    for &bit in mutations {
        let mut bad = code.clone();
        bad[1] ^= 1 << bit;
        assert!(lower(bad, &o).is_err(), "mutation {bit}");
    }
    assert!(lower(code.clone(), &Options { ieee: true, ..o }).is_err());
    assert!(lower(code.clone(), &Options { wave64: false, ..o }).is_err());
    assert!(
        lower(
            code.clone(),
            &Options {
                float_mode: 0xcc,
                ..o
            }
        )
        .is_err()
    );
    if let Some(path) = std::env::var_os("RELIFT_SQRT_ORACLE") {
        let scaled = code.len() == 2;
        let words = std::fs::read(path).unwrap();
        assert_eq!(words.len(), 17_829_888 * 4);
        let mut inputs: Vec<_> = (0..17_829_888).map(oracle_word).collect();
        if scaled {
            for x in &mut inputs {
                *x ^= 0x80000000;
            }
        }
        let output = run(&spv, &inputs, false);
        for ((x, actual), bytes) in inputs.iter().zip(output).zip(words.as_chunks::<4>().0) {
            let y = u32::from_le_bytes(*bytes);
            let expected = match (scaled, y) {
                (true, 0x80000000) => 0,
                (true, 1..=0x7f7fffff) => y + 0x800000,
                _ => y,
            };
            assert_eq!(actual, expected, "input={x:08x}");
        }
        eprintln!("SQRT scaled={scaled} exact words={}", inputs.len());
    }
}

#[test]
fn ps5_wave64_unary_sqrt_plain() {
    let pairs = [
        (0x3f800003, 0x3f800002),
        (0x80000001, 0x80000000),
        (0xff802345, 0xff802345),
        (0x40800000, 0x40000000),
        (0x40000000, 0x3fb504f3),
        (0x00800000, 0x20000000),
        (0xbf800000, 0xffc00000),
        (0x7f800000, 0x7f800000),
    ];
    sqrt_wave(vec![0x7e086702], &pairs, &[]);
}

#[test]
fn ps5_wave64_unary_sqrt_negative_double() {
    let pairs = [
        (0xbf800003, 0x40000002),
        (0x00000001, 0),
        (0x7f802345, 0xff802345),
        (0xc0800000, 0x40800000),
        (0xc0000000, 0x403504f3),
        (0x80800000, 0x20800000),
        (0x3f800000, 0xffc00000),
        (0xff800000, 0x7f800000),
    ];
    let bad = [8, 11, 13, 14, 15, 16, 19, 20, 21, 23, 24];
    sqrt_wave(vec![0x7e0866f9, 0x00164602], &pairs, &bad);
}

#[test]
fn ps5_rsq_matches_native_words() {
    let mut pairs: Vec<_> = CASES.iter().copied().cycle().take(64).collect();
    pairs.rotate_right(11);
    let (input, expected): (Vec<_>, Vec<_>) = pairs.into_iter().unzip();
    let o = options();
    let lower = |rsq| {
        let p = Isa::Ps5.decode_all(&kernel(rsq)).unwrap();
        let spv = lower_ps5_live_v2(&p, &o).unwrap();
        spirv_val(&spv);
        spv
    };
    let control = lower(vec![vop2(29, 4, 255, 2)[0], 0x1234_5678]);
    let copied: Vec<_> = input.iter().map(|x| x ^ 0x1234_5678).collect();
    assert_eq!(run(&control, &input, false), copied);
    eprintln!("RSQ dispatch control: all 64 lanes stored");
    let spv = lower(vop1(0x2e, 4, v(2)));
    if let Some(path) = std::env::var_os("RELIFT_RSQ_ORACLE") {
        assert!(std::env::var_os("RELIFT_RSQ_KRUN").is_some());
        const N: u32 = 1 << 23;
        const EXPONENT_ROWS: u32 = 2 * 256 * 2048;
        const SPECIAL: u32 = 4096;
        const COUNT: u32 = 2 * N + EXPONENT_ROWS + SPECIAL;
        let oracle = std::fs::read(path).unwrap();
        assert_eq!(oracle.len(), COUNT as usize * 4);
        let indices: Vec<_> = if std::env::var_os("RELIFT_RSQ_SAMPLE").is_some() {
            (0..4096).map(|i| i * 4351 % COUNT).collect()
        } else {
            (0..COUNT).collect()
        };
        let mut inputs: Vec<_> = input
            .into_iter()
            .chain(indices.iter().map(|&i| oracle_word(i)))
            .collect();
        inputs.resize(inputs.len().next_multiple_of(4096), 0);
        let actual = run(&spv, &inputs, true);
        for (i, e) in expected.into_iter().enumerate() {
            assert_eq!(actual[i], e, "{:08x}", inputs[i]);
        }
        let oracle = oracle.as_chunks::<4>().0;
        let mut mismatches = 0;
        let mut max_normal_ulp = 0;
        for (position, &index) in indices.iter().enumerate() {
            let x = inputs[position + 64];
            let a = actual[position + 64];
            let e = u32::from_le_bytes(oracle[index as usize]);
            if a != e {
                if mismatches < 8 {
                    eprintln!("RSQ difference: {x:08x} native {e:08x}, lowered {a:08x}");
                }
                mismatches += 1;
                if (0x0080_0000..0x7f80_0000).contains(&x) {
                    max_normal_ulp = max_normal_ulp.max(a.abs_diff(e));
                }
            }
        }
        eprintln!(
            "RSQ readback: {} oracle words, {mismatches} mismatches, max normal error {max_normal_ulp} ULP",
            indices.len()
        );
        assert_eq!(mismatches, 0);
    } else {
        let output = run(&spv, &input, true);
        for ((x, expected), actual) in input.into_iter().zip(expected).zip(output) {
            assert_eq!(actual, expected, "{x:08x}");
        }
    }
}

#[test]
fn ps5_rsq_guarded_requests_immutable_binding_two() {
    use relift_gpu_nv::spirv::op;
    let module = |words| {
        let code = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        let module = lower_ps5_live_v2(&code, &options()).unwrap();
        spirv_val(&module);
        module
    };
    let check = |spv: &[u32]| {
        let mut remaining = &spv[5..];
        let mut sets = Vec::new();
        let mut readonly = Vec::new();
        let mut binding = None;
        while !remaining.is_empty() {
            let (i, next) = remaining.split_at((remaining[0] >> 16) as usize);
            match (i[0] as u16, i.get(2)) {
                (op::DECORATE, Some(33)) if i[3] == 2 => binding = Some(i[1]),
                (op::DECORATE, Some(34)) if i[3] == 0 => sets.push(i[1]),
                (op::DECORATE, Some(24)) => readonly.push(i[1]),
                _ => {}
            }
            remaining = next;
        }
        binding.map(|id| sets.contains(&id) && readonly.contains(&id))
    };
    assert_eq!(check(&module(vop1(1, 4, v(2)))), None);
    assert_eq!(check(&module(vop1(0x2e, 4, v(2)))), Some(true));
}

#[test]
fn ngg_rsq_native_words() {
    use super::common::{builtin, exp};
    let lower = |op, o: &Options| {
        let words = prog(&[
            vec![
                0x9390ff03, 0x80008, 0x8713ff03, 255, 0x8f118c10, 0x887c1311, 0xbf800000,
                0xbf900009, 0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1,
            ],
            op,
            exp(13, 4, false, false, [0, 0, 8, 0]),
            exp(12, 15, true, false, [6; 4]),
        ]);
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), o)
    };
    let o = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::graphics(Stage::Geometry, 0, 0)
    };
    let op = vop1(0x2e, 6, v(5));
    let spv = lower(op.clone(), &o).expect("NGG measured RSQ");
    spirv_val(&spv);
    let m = Module::parse(&spv);
    let table = payload();
    for &(x, y) in CASES {
        let mut env = env();
        env.uniforms.insert((0, 0), 0x10000);
        env.uniforms.insert((0, 1), 0x20000);
        env.uniforms.insert((0, 2), 0x30000);
        env.io.insert(builtin(1, 42), 0x60000);
        env.io.insert(builtin(1, 43), 0x70000);
        env.io.insert(builtin(3, 0), 0x80000);
        let regions = vec![
            (0x10000, bytes(&[0; 36])),
            (0x20000, bytes(&[0])),
            (0x30000, bytes(&table)),
            (0x60000, bytes(&[x])),
            (0x70000, bytes(&[0])),
            (0x80000, bytes(&[0xdeadbeef; 4])),
        ];
        let mut run = Run::new(&m, &env, Memory { regions });
        run.main();
        for c in 0..4 {
            assert_eq!(run.mem.read(0x80000 + c * 4, 4), u64::from(y), "{x:08x}");
        }
    }
    for bad in [
        Options { wave64: false, ..o },
        Options { ieee: true, ..o },
        Options {
            float_mode: 0xf0,
            ..o
        },
        Options {
            float_mode: 0xc1,
            ..o
        },
    ] {
        assert!(lower(op.clone(), &bad).is_err());
    }
    for bad in [
        vop1(0x2e, 6, v(4)),
        vop1(0x2e, 6, 242),
        vop1(0x2e, 8, v(5)),
        vop3m(0x1ae, 6, [v(5), 0, 0], 0, 0, 0),
    ] {
        assert!(lower(bad, &o).is_err());
    }
}

#[test]
fn mixed_wave_math_requires_plain_wave64_inputs() {
    use relift_gpu_amdgpu::lower::{lower_mixed_center, lower_mixed_center_wave};

    let mut o = Options::graphics(Stage::Pixel, 11, 2);
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    for op in [0x2a, 0x2e] {
        let code = |alu| {
            let words = prog(&[
                vec![0xbefc030b, 0xc8080000, 0xc8090001, 0xc8020402],
                alu,
                vec![0xf800180f, 0x04020002],
            ]);
            Isa::Ps5.decode_all(&words).unwrap()
        };
        let p = code(vop1(op, 4, v(0)));
        assert!(lower_mixed_center(&p, &o, 2).is_err());
        spirv_val(&lower_mixed_center_wave(&p, &o, 2, 64).unwrap());
        assert!(lower_mixed_center_wave(&p, &o, 2, 32).is_err());
        for bad in [
            Options { ieee: true, ..o },
            Options {
                float_mode: 0xf0,
                ..o
            },
            Options {
                native_f32_flush: true,
                ..o
            },
        ] {
            assert!(lower_mixed_center_wave(&p, &bad, 2, 64).is_err());
        }
        for bad in [vop1(op, 4, 0), vop3m(0x180 + op, 4, [v(0), 0, 0], 0, 0, 0)] {
            let err = lower_mixed_center_wave(&code(bad), &o, 2, 64).unwrap_err();
            assert!(err.to_string().contains("plain VOP1 VGPR"));
        }
    }
}

#[test]
fn mixed_wave_math_binds_rsq_after_logexp_and_replaces_mask() {
    use super::common::{builtin, in_loc, out_loc};
    use relift_gpu_amdgpu::lower::{LOGEXP_WORDS, lower_mixed_center, lower_mixed_center_wave};

    let words = [
        0xbefc030b, 0xc8080000, 0xc8090001, 0xc8020402, 0x7c020500, 0xf4201a80, 0xfa000000,
        0xbf8cc07f, 0x7e08026a, 0x7e045d00, 0x7e065500, 0xf800180f, 0x04000302, 0xbf810000,
    ];
    let mut o = Options::graphics(Stage::Pixel, 11, 2);
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    assert!(lower_mixed_center(&p, &o, 2).is_err());
    let spv = lower_mixed_center_wave(&p, &o, 2, 64).unwrap();
    spirv_val(&spv);
    let module = Module::parse(&spv);
    let mut table = vec![0xdeadbeef; LOGEXP_WORDS as usize];
    table.extend(payload());
    let mut env = env();
    env.uniforms.insert((1, 0), 0x10000);
    env.uniforms.insert((1, 1), 0x20000);
    env.uniforms.insert((1, 2), 0x30000);
    env.uniforms.insert((1, 7), 0x60000);
    env.io.insert(builtin(1, 5286), 0x70000);
    env.io.insert(in_loc(0), 0x80000);
    env.io.insert(in_loc(1), 0x90000);
    env.io.insert(out_loc(0), 0xa0000);
    for (x, rsq, rcp) in [
        (0, 0x7f800000, 0x7f800000),
        (0x80000001, 0xff800000, 0xff800000),
        (0x7f800000, 0, 0),
        (0x7fc01234, 0x7fc01234, 0x7fc01234),
        (0x40000000, 0x3f3504f3, 0x3f000000),
    ] {
        let regions = vec![
            (0x10000, bytes(&[0; 36])),
            (0x20000, bytes(&[0])),
            (0x30000, bytes(&table)),
            (0x60000, bytes(&[0x41301234; 128])),
            (0x70000, bytes(&[0x3f800000, 0, 0])),
            (0x80000, bytes(&[0x3f800000; 12])),
            (0x90000, bytes(&[x; 4])),
            (0xa0000, bytes(&[0xdeadbeef; 4])),
        ];
        let mut run = Run::new(&module, &env, Memory { regions });
        run.main();
        for (k, expected) in [rsq, rcp, x, 0x41301234].into_iter().enumerate() {
            assert_eq!(run.mem.read(0xa0000 + k as u64 * 4, 4) as u32, expected);
        }
    }
    for (at, change) in [(7, 0xbf800000), (7, 0xbf8cc17f), (5, 0xf4201ac0)] {
        let mut bad = words;
        bad[at] = change;
        let p = Isa::Ps5.decode_all(&bad).unwrap();
        let err = lower_mixed_center_wave(&p, &o, 2, 64).unwrap_err();
        assert!(err.to_string().contains("observable guest wave"));
    }
}

#[test]
fn ps5_rsq_other_forms_stop() {
    let opcode = 0x2e;
    let o = options();
    let refuses = |inst, options: &Options| {
        let p = Isa::Ps5.decode_all(&prog(&[inst])).unwrap();
        let actual = Isa::Ps5.lower(&p, options);
        assert!(
            matches!(&actual, Err(e) if e.to_string().contains("V_RSQ_F32")),
            "{actual:?}"
        );
    };
    for inst in [
        vop1(opcode, 4, 0),
        vec![vop1(opcode, 4, 255)[0], 0x3f800000],
        vec![vop1(opcode, 4, 249)[0], 0x00060602],
        vec![vop1(opcode, 4, 233)[0], 0xfac68802],
        vec![vop1(opcode, 4, 250)[0], 0xff00e402],
        vop3m(0x1ae, 4, [v(2), 0, 0], 0, 0, 0),
        vop3m(0x1ae, 4, [v(2), 0, 0], 1, 0, 0),
        vop3m(0x1ae, 4, [v(2), 0, 0], 0, 1, 1),
    ] {
        refuses(inst, &o);
    }
    for o in [
        Options { wave64: false, ..o },
        Options {
            float_mode: 0xf0,
            ..o
        },
        Options { ieee: true, ..o },
        Options {
            stage: Stage::Vertex,
            workgroup: None,
            wave64: false,
            ..o
        },
    ] {
        refuses(vop1(opcode, 4, v(2)), &o);
    }
}
