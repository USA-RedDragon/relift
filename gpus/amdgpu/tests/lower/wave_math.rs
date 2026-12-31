use super::common::{EXEC_LO, env, global, int, prog, sop1, sopp, spirv_val, v, vop1, vop2};
use relift_gpu_amdgpu::lower::{
    ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, GFX_TRIG_WORDS, LOGEXP_BINDING, LOGEXP_SET, Lower,
    Options, lower_ps5_wave_math,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Memory, Module, Run};
use std::path::Path;

const OPS: [u32; 4] = [46, 51, 53, 54];
const MASK: u64 = 0x5555_5555_aaaa_aaaa;
const KEEP: u32 = 0xdead_beef;

/// Input, RSQ, SQRT, SIN and COS. Native words from the RSQ/SQRT
/// fixtures and the gfx1036 graphics trig capture in trig_pixels.inc.
const CASES: [[u32; 5]; 13] = [
    [0, 0x7f800000, 0, 0, 0x3f800000],
    [0x80000000, 0xff800000, 0x80000000, 0x80000000, 0x3f800000],
    [1, 0x7f800000, 0, 0, 0x3f800000],
    [0x80000001, 0xff800000, 0x80000000, 0x80000000, 0x3f800000],
    [0x00800000, 0x5f000000, 0x20000000, 0x01c90fd5, 0x3f800000],
    [0x7f800000, 0, 0x7f800000, 0xffc00000, 0xffc00000],
    [0xff800000, 0xffc00000, 0xffc00000, 0xffc00000, 0xffc00000],
    [0x7f800001; 5],
    [0xffc3579b; 5],
    [0x3e000000, 0x403504f3, 0x3eb504f3, 0x3f3504f4, 0x3f3504f3],
    [0x3e800000, 0x40000000, 0x3f000000, 0x3f800000, 0],
    [0x3f000000, 0x3fb504f3, 0x3f3504f3, 0, 0xbf800000],
    [0x40000000, 0x3f3504f3, 0x3fb504f3, 0, 0x3f800000],
];

fn options() -> Options {
    let mut o = Options::compute_wave(5, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.compute_sdwa_dx10_clamp = Some(true);
    o
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_le_bytes()).collect()
}

fn kernel(ops: &[u32]) -> Vec<u32> {
    let mut code = vec![
        vop2(26, 1, int(2), 0),
        global(12, 2, 1, 0, 0, 0),
        sopp(12, 0),
    ];
    for (k, &op) in ops.iter().enumerate() {
        code.extend([
            vop1(1, 3, 4),
            sop1(4, EXEC_LO, 2),
            vop1(op, 3, v(2)),
            sop1(4, EXEC_LO, int(-1)),
            global(28, 0, 1, 3, 0, 256 * (k as i32 + 1)),
        ]);
    }
    prog(&code)
}

fn check(ops: &[u32], table: Option<Vec<u8>>) {
    let program = Isa::Ps5.decode_all(&kernel(ops)).unwrap();
    let bound = table.is_some();
    let (spv, abi) = lower_ps5_wave_math(&program, &options(), bound).unwrap();
    assert_eq!(abi, if bound { 3 } else { 0 });
    assert_eq!(super::logexp::table_ids(&spv).len(), usize::from(bound));
    spirv_val(&spv);
    let mut args = [0; ABI_WORDS as usize];
    args[0] = 0x1000;
    args[ABI_MEMORY_BASE as usize] = args[0];
    args[2] = MASK as u32;
    args[3] = (MASK >> 32) as u32;
    args[4] = KEEP;
    let mut input = vec![0x55555555; 64 * (1 + ops.len())];
    let mut expected = input.clone();
    for lane in 0..64 {
        let row = CASES[(lane / 2) % CASES.len()];
        input[lane] = row[0];
        expected[lane] = row[0];
        for (k, op) in ops.iter().enumerate() {
            let column = OPS.iter().position(|x| x == op).unwrap() + 1;
            expected[64 * (k + 1) + lane] = if MASK >> lane & 1 == 1 {
                row[column]
            } else {
                KEEP
            };
        }
    }
    let module = Module::parse(&spv);
    let mut config = env();
    config.uniforms.insert((0, 0), 0x10000);
    config.uniforms.insert((0, 1), 0x20000);
    let mut regions = vec![(0x10000, bytes(&args)), (0x20000, bytes(&input))];
    if let Some(bank) = table {
        assert_eq!(bank.len(), GFX_TRIG_WORDS as usize * 4);
        config
            .uniforms
            .insert((LOGEXP_SET, LOGEXP_BINDING), 0x30000);
        if let Some(dir) = std::env::var_os("RELIFT_WAVE_MATH") {
            relift_cache::write_if_changed(&Path::new(&dir).join("bank"), &bank).unwrap();
        }
        regions.push((0x30000, bank));
    }
    let mut run = Run::new(&module, &config, Memory { regions });
    run.main();
    assert_eq!(run.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
    for (k, word) in expected.iter().enumerate() {
        let actual = run.mem.read(0x20000 + k as u64 * 4, 4) as u32;
        assert_eq!(actual, *word, "wave math word {k}");
    }
    if bound && let Some(dir) = std::env::var_os("RELIFT_WAVE_MATH") {
        for (name, words) in [
            ("wave.spv", spv.as_slice()),
            ("abi.in", args.as_slice()),
            ("mem.in", input.as_slice()),
            ("expected", expected.as_slice()),
        ] {
            relift_cache::write_if_changed(&Path::new(&dir).join(name), &bytes(words)).unwrap();
        }
    }
}

#[test]
fn wave_math_exec() {
    check(&[51], None);
    let mut bank = bytes(&super::logexp::payload());
    bank.extend(bytes(&super::rsq::payload()));
    for name in ["cos-table.zst", "sin-table.zst"] {
        let data = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../guests/orbis/stage/data");
        let file = std::fs::File::open(data.join(name)).unwrap();
        bank.extend(zstd::decode_all(file).unwrap());
    }
    check(&OPS, Some(bank));
}

#[test]
fn wave_math_guards() {
    let o = options();
    let refuse = |inst, opts: &Options, bank, why: &str| {
        let p = Isa::Ps5.decode_all(&prog(&[inst])).unwrap();
        let err = lower_ps5_wave_math(&p, opts, bank).unwrap_err();
        assert!(err.to_string().contains(why), "{err}");
    };
    for op in OPS {
        let valid = vop1(op, 3, v(2));
        let p = Isa::Ps5
            .decode_all(&prog(std::slice::from_ref(&valid)))
            .unwrap();
        assert!(Isa::Ps5.lower(&p, &o).is_err());
        refuse(vop1(op, 3, 0), &o, true, "plain VOP1 VGPR");
        refuse(
            vec![vop1(op, 3, 249)[0], 0x0006_0602],
            &o,
            true,
            "plain VOP1 VGPR",
        );
        if op != 51 {
            refuse(valid.clone(), &o, false, "requires graphics math ABI 3");
        }
        for bad in [
            Options { wave64: false, ..o },
            Options { ieee: true, ..o },
            Options {
                float_mode: 0xc1,
                ..o
            },
            Options {
                workgroup: None,
                ..o
            },
            Options {
                known_answer: true,
                ..o
            },
        ] {
            refuse(valid.clone(), &bad, true, "Wave64 c0");
        }
    }
    refuse(
        vec![vop2(8, 3, 249, 2)[0], 0x0686_c66a],
        &o,
        false,
        "MUL scalar source",
    );
    for bits in [0x0606_c602, 0x0606_4602, 0x0606_2602, 0x0606_8602] {
        let valid = vec![vop2(8, 3, 249, 2)[0], bits];
        let p = Isa::Ps5
            .decode_all(&prog(std::slice::from_ref(&valid)))
            .unwrap();
        let (spv, abi) = lower_ps5_wave_math(&p, &o, false).unwrap();
        assert_eq!(abi, 0);
        spirv_val(&spv);
        for key in [None, Some(false)] {
            let bad = Options {
                compute_sdwa_dx10_clamp: key,
                ..o
            };
            refuse(valid.clone(), &bad, true, "MUL requires DX10");
        }
    }
    let p = Isa::Ps5.decode_all(&prog(&[vop2(8, 3, v(0), 0)])).unwrap();
    let (words, abi) = lower_ps5_wave_math(&p, &o, true).unwrap();
    assert_eq!(abi, 0);
    assert_eq!(words, Isa::Ps5.lower(&p, &o).unwrap());
}
