use super::common::{
    EXEC_LO, LIT, VCC_HI, VCC_LO, env, global, int, prog, sop1, sopp, spirv_val, v, vop1, vop2,
    vop3m, vopc,
};
use relift_gpu_amdgpu::lower::{
    ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Lower, Options, lower_ps5_wave_forms,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Memory, Module, Run};
use std::path::Path;

mod query;

const KEEP: u32 = 0xdead_beef;
const MASK: u64 = 0x5555_5555_aaaa_aaaa;
const HALF: u32 = 0x3f00_0000;
const ONE: u32 = 0x3f80_0000;
const NEG_ZERO: u32 = 0x8000_0000;

fn options() -> Options {
    let mut o = Options::compute_wave(16, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.compute_sdwa_dx10_clamp = Some(true);
    o
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_le_bytes()).collect()
}

fn check(
    label: &str,
    code: &[Vec<u32>],
    users: &[u32],
    input: &[u32],
    expected: &[u32],
    fault: u32,
) {
    let program = Isa::Ps5.decode_all(&prog(code)).unwrap();
    let spv = lower_ps5_wave_forms(&program, &options()).unwrap();
    spirv_val(&spv);
    let mut args = [0; ABI_WORDS as usize];
    args[0] = 0x1000;
    args[ABI_MEMORY_BASE as usize] = args[0];
    args[2] = MASK as u32;
    args[3] = (MASK >> 32) as u32;
    args[4] = KEEP;
    args[6] = args[0] + 2048;
    args[8..8 + users.len()].copy_from_slice(users);
    let module = Module::parse(&spv);
    let mut config = env();
    config.uniforms.insert((0, 0), 0x10000);
    config.uniforms.insert((0, 1), 0x20000);
    let regions = vec![(0x10000, bytes(&args)), (0x20000, bytes(input))];
    let mut run = Run::new(&module, &config, Memory { regions });
    run.main();
    assert_eq!(
        run.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4),
        u64::from(fault)
    );
    for (k, word) in expected.iter().enumerate() {
        let actual = run.mem.read(0x20000 + k as u64 * 4, 4) as u32;
        assert_eq!(actual, *word, "{label} word {k}");
    }
    if let Some(dir) = std::env::var_os("RELIFT_WAVE_FORMS") {
        let write = |suffix: &str, data: &[u32]| {
            let path = Path::new(&dir).join(format!("{label}.{suffix}"));
            relift_cache::write_if_changed(&path, &bytes(data)).unwrap();
        };
        write("spv", &spv);
        write("abi", &args);
        args[ABI_FAULT as usize] = fault;
        write("after", &args);
        write("mem", input);
        write("expected", expected);
    }
}

fn refuse(op: Vec<u32>, why: &str) {
    let p = Isa::Ps5.decode_all(&prog(&[op])).unwrap();
    let err = lower_ps5_wave_forms(&p, &options()).unwrap_err();
    assert!(err.to_string().contains(why), "{err}");
}

fn store(reg: u32, index: usize) -> Vec<u32> {
    let base = if index < 512 { 0 } else { 6 };
    global(28, 0, 1, reg, base, (index % 512) as i32 * 4)
}

fn neq(dst: u32, src: u32) -> Vec<u32> {
    vec![vopc(13, 249, VCC_LO)[0], 0x8686_0000 | dst << 8 | src]
}

fn extrema(op: u32, control: u32) -> Vec<u32> {
    vec![vop2(op, 4, 249, 3)[0], 0x0606_0602 | control]
}

fn mad(neg: u32, scale: u32, literal: bool) -> Vec<u32> {
    let add = if literal { LIT } else { 240 };
    let mut inst = vop3m(321, 4, [v(2), v(3), add], 0, neg, scale);
    if scale == 0 {
        inst[0] |= 0x8000;
    }
    if literal {
        inst.push(HALF);
    }
    inst
}

#[test]
fn float_exec() {
    let mut code = vec![
        vop2(26, 1, int(2), 0),
        global(12, 2, 1, 0, 0, 0),
        global(12, 3, 1, 0, 0, 256),
        sopp(12, 0),
    ];
    let mut expected = Vec::new();
    let rows = [
        [NEG_ZERO, 0, NEG_ZERO, 0, 0, 0],
        [0, NEG_ZERO, NEG_ZERO, 0, 0, 0],
        [0x7fc0_0001, HALF, HALF, HALF, HALF, HALF],
        [ONE, 0xff80_0001, ONE, ONE, ONE, ONE],
        [0x7fc0_0012, 0xffc0_0034, 0xffc0_0034, 0xffc0_0034, 0, 0],
        [0x8000_0001, 1, NEG_ZERO, 0, 0, 0],
        [0xbf80_0000, 0x4000_0000, 0xbf80_0000, 0x4000_0000, 0, ONE],
    ];
    for (column, op) in [0, 0, 15, 16, 15, 16].into_iter().enumerate() {
        if column >= 2 {
            let control = if column >= 4 { 0x2000 } else { 0 };
            code.extend([
                vop1(1, 4, 4),
                sop1(4, EXEC_LO, 2),
                extrema(op, control),
                sop1(4, EXEC_LO, int(-1)),
                global(28, 0, 1, 4, 0, column as i32 * 256),
            ]);
        }
        for lane in 0..64 {
            expected.push(if column < 2 || MASK >> lane & 1 != 0 {
                rows[(lane / 2) % rows.len()][column]
            } else {
                KEEP
            });
        }
    }
    for (inst, value) in [
        (mad(0, 0, true), 0x3f40_0000),
        (mad(1, 0, false), 0x3e80_0000),
        (mad(4, 0, false), 0),
        (mad(0, 0, false), 0x3f40_0000),
        (mad(0, 3, false), 0x3ec0_0000),
    ] {
        code.extend([
            vop1(1, 2, 240),
            vop1(1, 3, 240),
            vop1(1, 4, 4),
            sop1(4, EXEC_LO, 2),
            inst,
            sop1(4, EXEC_LO, int(-1)),
            store(4, expected.len()),
        ]);
        expected.extend((0..64).map(|lane| if MASK >> lane & 1 != 0 { value } else { KEEP }));
    }
    let mut input = expected.clone();
    input[128..].fill(0x5555_5555);
    check("float", &code, &[], &input, &expected, 0);
}

#[test]
fn compare_exec() {
    let mut code = vec![vop2(26, 1, int(2), 0)];
    let mut expected = Vec::new();
    let literal = |dst, bits| [sop1(3, dst, LIT), vec![bits]].concat();
    for dst in [0, 0xea] {
        for (old, src, low, high) in [
            (0, 242, ONE, 0x9555_1111),
            (0x7fc0_1234, 128, ONE, 0x9555_1111),
            (NEG_ZERO, 128, 0, 0),
            (1, 128, 0, 0),
        ] {
            code.extend([
                literal(VCC_LO, old),
                literal(VCC_HI, KEEP),
                literal(EXEC_LO, ONE),
                literal(EXEC_LO + 1, 0x9555_1111),
                neq(dst, src),
                sop1(4, EXEC_LO, int(-1)),
            ]);
            for (reg, value) in [(VCC_LO, low), (VCC_HI, high)] {
                code.extend([vop1(1, 2, reg), store(2, expected.len())]);
                expected.extend([value; 64]);
            }
        }
    }
    check(
        "compare",
        &code,
        &[],
        &vec![KEEP; expected.len()],
        &expected,
        0,
    );
}

#[test]
fn float_guards() {
    let p = Isa::Ps5.decode_all(&prog(&[neq(0, 128)])).unwrap();
    let o = options();
    assert!(Isa::Ps5.lower(&p, &o).is_err());
    for bad in [
        Options { wave64: false, ..o },
        Options {
            native_f32_flush: true,
            ..o
        },
        Options { ieee: true, ..o },
        Options {
            float_mode: 0xc1,
            ..o
        },
        Options {
            compute_sdwa_dx10_clamp: None,
            ..o
        },
        Options {
            known_answer: true,
            ..o
        },
        Options {
            workgroup: None,
            ..o
        },
    ] {
        let err = lower_ps5_wave_forms(&p, &bad).unwrap_err();
        assert!(err.to_string().contains("Wave64 c0"), "{err}");
    }
    refuse(neq(1, 128), "wave64 overlap");
    refuse(neq(0, 8), "wave64 overlap");
    refuse(
        vec![vopc(13, 249, VCC_HI)[0], 0x8686_0080],
        "wave64 overlap",
    );
    refuse(extrema(15, 0x6000), "reserved SDWA");
    refuse(extrema(16, 0x2800), "reserved SDWA");
    refuse(mad(0, 2, false), "OMOD");
    refuse(mad(2, 0, false), "CLAMP");
    refuse(extrema(8, 0xc000), "modified MUL");
    let p = Isa::Ps5.decode_all(&prog(&[vop2(16, 4, v(2), 3)])).unwrap();
    assert_eq!(
        lower_ps5_wave_forms(&p, &o).unwrap(),
        Isa::Ps5.lower(&p, &o).unwrap()
    );
}
