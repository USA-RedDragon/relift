use super::common::{EXEC_LO, env, global, int, prog, sop1, sopp, spirv_val, v, vop1, vop2, vop3};
use relift_gpu_amdgpu::lower::{ABI_MEMORY_BASE, ABI_WORDS, Lower, Options, lower_ps5_wave_math};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Memory, Module, Run};
use std::path::Path;

const MASK: u64 = 0x5555_5555_aaaa_aaaa;
const KEEP: u32 = 0xdead_beef;

fn options() -> Options {
    let mut o = Options::compute_wave(6, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.compute_sdwa_dx10_clamp = Some(true);
    o
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_le_bytes()).collect()
}

fn sdwa(op: u32, controls: u32) -> Vec<u32> {
    vec![vop1(op, 3, 249)[0], controls | 2]
}

fn mix(op: u32, controls: u32, addend: u32, neg: u32) -> Vec<u32> {
    vec![
        0xcc00_0003 | op << 16 | controls,
        v(2) | v(4) << 9 | addend << 18 | 2 << 27 | neg << 29,
    ]
}

fn check(name: &str, ops: &[Vec<u32>], cases: &[[u32; 8]]) {
    let mut code = vec![
        vop2(26, 1, int(2), 0),
        global(12, 2, 1, 0, 0, 0),
        sopp(12, 0),
        vop1(1, 4, 5),
    ];
    for (k, op) in ops.iter().enumerate() {
        code.extend([
            vop1(1, 3, 4),
            sop1(4, EXEC_LO, 2),
            op.clone(),
            sop1(4, EXEC_LO, int(-1)),
            global(28, 0, 1, 3, 0, 256 * (k as i32 + 1)),
        ]);
    }
    let program = Isa::Ps5.decode_all(&prog(&code)).unwrap();
    let o = options();
    assert!(Isa::Ps5.lower(&program, &o).is_err());
    let (spv, abi) = lower_ps5_wave_math(&program, &o, false).unwrap();
    assert_eq!(abi, 0);
    spirv_val(&spv);
    let mut args = [0; ABI_WORDS as usize];
    args[0] = 0x1000;
    args[ABI_MEMORY_BASE as usize] = args[0];
    args[2] = MASK as u32;
    args[3] = (MASK >> 32) as u32;
    args[4] = KEEP;
    args[5] = 0x3c00_bc00;
    let mut input = vec![0x55555555; 64 * (1 + ops.len())];
    let mut expected = input.clone();
    for lane in 0..64 {
        let row = cases[(lane / 2) % cases.len()];
        input[lane] = row[0];
        expected[lane] = row[0];
        for k in 1..=ops.len() {
            expected[64 * k + lane] = if MASK >> lane & 1 == 1 { row[k] } else { KEEP };
        }
    }
    let module = Module::parse(&spv);
    let mut config = env();
    config.uniforms.insert((0, 0), 0x10000);
    config.uniforms.insert((0, 1), 0x20000);
    let regions = vec![(0x10000, bytes(&args)), (0x20000, bytes(&input))];
    let mut run = Run::new(&module, &config, Memory { regions });
    run.main();
    for (addr, words) in [(0x10000, args.as_slice()), (0x20000, expected.as_slice())] {
        for (k, word) in words.iter().enumerate() {
            let actual = run.mem.read(addr + k as u64 * 4, 4) as u32;
            assert_eq!(actual, *word, "{name} word {k}");
        }
    }
    if let Some(dir) = std::env::var_os("RELIFT_WAVE_HALF") {
        for (suffix, words) in [
            ("spv", spv.as_slice()),
            ("abi", args.as_slice()),
            ("mem", input.as_slice()),
            ("expected", expected.as_slice()),
        ] {
            let path = Path::new(&dir).join(format!("{name}.{suffix}"));
            relift_cache::write_if_changed(&path, &bytes(words)).unwrap();
        }
    }
}

#[test]
fn expand() {
    let cases = [
        [0x80000000, 0, 0x80000000],
        [0xfc007c00, 0x7f800000, 0xff800000],
        [0x7c017e55, 0x7fcaa000, 0x7f802000],
        [0x80010001, 0x33800000, 0xb3800000],
        [0x7bff0400, 0x38800000, 0x477fe000],
    ]
    .map(|[x, lo, hi]| [x, lo, hi, lo, hi, 0, 0, 0]);
    let mut high = vop3(395, 3, [v(2), 0, 0]);
    high[0] |= 1 << 11;
    check(
        "expand",
        &[
            vop1(11, 3, v(2)),
            sdwa(11, 0x00050600),
            sdwa(11, 0x00040600),
            high,
        ],
        &cases,
    );
}

#[test]
fn narrow() {
    let cases = [
        [0, 0, 0],
        [0x80000000, 0x8000, 0x8000],
        [1, 0, 0],
        [0x80000001, 0x8000, 0x8000],
        [0x7f800000, 0x7c00, 0x7c00],
        [0xff800000, 0xfc00, 0xfc00],
        [0x7f800001, 0x7e00, 0x7e00],
        [0xffcaa000, 0xfe55, 0xfe55],
        [0x33000000, 0, 0],
        [0x33000001, 1, 0],
        [0x33800000, 1, 1],
        [0x3f801000, 0x3c00, 0x3c00],
        [0x3f803000, 0x3c02, 0x3c01],
        [0x477fe000, 0x7bff, 0x7bff],
        [0x477ff000, 0x7c00, 0x7bff],
        [0xff7fffff, 0xfc00, 0xfbff],
    ]
    .map(|[x, rne, rtz]| {
        [
            x,
            0xdead0000 | rne,
            rne << 16 | 0xbeef,
            0x20050000 | rtz,
            rtz << 16 | 0x2005,
            0,
            0,
            0,
        ]
    });
    check(
        "narrow",
        &[
            sdwa(10, 0x00061400),
            sdwa(10, 0x00061500),
            vop2(47, 3, v(2), 4),
            vop3(303, 3, [v(4), v(2), 0]),
        ],
        &cases,
    );
}

#[test]
fn mixed() {
    let cases = [
        [0, 0, 0, 0],
        [0x80000000, 0x80000000, 0, 0],
        [0x80000001, 0x80000000, 0, 0],
        [1, 0, 0, 0],
        [0x7f800000, 0x7f800000, 0x3c00, 0x3c00],
        [0xff800000, 0xff800000, 0, 0],
        [0x7f800001, 0x7f800001, 0, 0],
        [0x33800000, 0x33800000, 1, 1],
        [0x33000000, 0x33000000, 0, 1],
        [0x3f001000, 0x3f001000, 0x3800, 0x3801],
        [0x477ff000, 0x477ff000, 0x3c00, 0x3c00],
    ]
    .map(|[x, full, half, above]| {
        [
            x,
            full,
            full,
            0xdead0000 | half,
            half << 16 | 0xbeef,
            0xdead0000 | above,
            0,
            0,
        ]
    });
    let mut literal = mix(33, 0x9000, 255, 0);
    literal.push(0x00800000);
    check(
        "mixed",
        &[
            mix(32, 0x1000, int(0), 4),
            mix(32, 0, int(0), 6),
            mix(33, 0x9000, int(0), 0),
            mix(34, 0x9000, int(0), 0),
            literal,
        ],
        &cases,
    );
}

#[test]
fn refusals() {
    let refuse = |inst, o: &Options, why: &str| {
        let p = Isa::Ps5.decode_all(&prog(&[inst])).unwrap();
        let err = lower_ps5_wave_math(&p, o, false).unwrap_err();
        assert!(err.to_string().contains(why), "{err}");
    };
    let o = options();
    let mut reserved = mix(32, 0, int(0), 0);
    reserved[0] |= 1 << 23;
    let mut pack = vop3(303, 3, [v(2), v(4), 0]);
    pack[0] |= 1 << 11;
    for (inst, why) in [
        (vop1(10, 3, v(2)), "compact narrow sibling"),
        (sdwa(10, 0x00060600), "DWORD narrow sibling"),
        (vop2(57, 3, v(2), 4), "compact MAX sibling"),
        (
            vec![vop2(57, 3, 249, 4)[0], 0x06062602],
            "DWORD MAX sibling",
        ),
        (sdwa(10, 0x00060400), "half SDWA controls"),
        (sdwa(11, 0x00030600), "half SDWA controls"),
        (pack, "PKRTZ controls"),
        (mix(33, 0, int(0), 4), "MIX half NaN payload"),
        (mix(34, 0, int(0), 4), "MIX half NaN payload"),
        (mix(33, 0x1000, int(0), 0), "MIX half NaN payload"),
        (reserved, "MIX reserved"),
        (
            vec![0xcc20_0003, v(2) | 242 << 9 | int(0) << 18 | 2 << 27],
            "MIX half inline float",
        ),
        (
            vec![vop2(57, 3, 249, 4)[0], 0x06061402],
            "wave MAX controls",
        ),
    ] {
        refuse(inst, &o, why);
    }
    for dx10 in [None, Some(false)] {
        refuse(
            mix(33, 0x9000, int(0), 0),
            &Options {
                compute_sdwa_dx10_clamp: dx10,
                ..o
            },
            "MIX requires DX10",
        );
    }
    refuse(
        vop1(11, 3, v(2)),
        &Options {
            float_mode: 0xf0,
            ..o
        },
        "Wave64 c0",
    );
}
