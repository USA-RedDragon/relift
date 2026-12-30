use crate::common::*;
use relift_gpu_amdgpu::lower::{ABI_USER_SGPR, ABI_WORDS, Lower, LowerError, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

const A: u32 = 0xc000_3e00;
const B: u32 = 0x4200_3800;
const C: u32 = 0x4400_bc00;
const CASES: [(u32, u32); 5] = [
    (14, 0xc000_b400),
    (15, 0x3c00_4000),
    (16, 0xc600_3a00),
    (17, 0xc000_3800),
    (18, 0x4200_3e00),
];

fn packed(op: u32, a: u32, b: u32, c: u32) -> Vec<u32> {
    let third = if op == 14 { c << 18 } else { 0 };
    vec![0xcc00_4002 | op << 16, a | b << 9 | third | 3 << 27]
}

fn check(inst: Vec<u32>, inputs: [u32; 3], expected: u32) {
    let mut o = options();
    o.dx10_clamp = Some(true);
    let mut wave = Wave::new();
    wave.s[EXEC_LO as usize] = 0x8000_0001;
    for (k, value) in inputs.into_iter().enumerate() {
        wave.splat(k + 2, value);
    }
    let p = Isa::Ps5.decode_all(&prog(&[inst])).unwrap();
    let shader = Isa::Ps5.lower(&p, &o).unwrap();
    spirv_val(&shader);
    let out = run_module(&relift_gpu_spvi::Module::parse(&shader), &wave);
    for (lane, &word) in out.v[2].iter().enumerate() {
        let want = if matches!(lane, 0 | 31) {
            expected
        } else {
            inputs[0]
        };
        assert_eq!(word, want, "{} lane {lane}", p[0].name());
    }
}

#[test]
fn packed_half_both_results_use_the_original_sources() {
    for (op, expected) in CASES {
        check(packed(op, v(2), v(3), v(4)), [A, B, C], expected);
        let mut literal = packed(op, LIT, v(3), v(4));
        literal.push(A);
        check(literal, [0xdead_beef, B, C], expected);
    }
    check(
        packed(14, v(2), v(3), v(4)),
        [0x3bfe_3c01, 0x3c01_3bfe, 0xbc00_bc00],
        0x8010_8010,
    );
    check(packed(15, v(2), 242, 0), [A, B, C], 0xc000_4100);
    check(
        packed(17, v(2), v(3), 0),
        [0x0000_7e01, 0x8000_3c00, C],
        0x8000_3c00,
    );
    check(
        packed(18, v(2), v(3), 0),
        [0x8000_3c00, 0x0000_7e01, C],
        0x0000_3c00,
    );
    let mut add = packed(15, v(2), v(3), 0);
    add[0] |= 1 << 11;
    add[1] ^= 1 << 27;
    check(add.clone(), [A, B, C], 0x4480_be00);
    add[0] |= 1 << 8;
    add[1] |= 2 << 29;
    check(add.clone(), [A, B, C], 0x3e00_c100);
    add[0] |= 1 << 15;
    check(add, [A, B, C], 0x3c00_0000);
}

#[test]
fn packed_half_clamp_requires_known_nan_policy() {
    let mut inst = packed(15, v(2), v(3), 0);
    inst[0] |= 1 << 15;
    let p = Isa::Ps5.decode_all(&prog(&[inst])).unwrap();
    assert!(
        matches!(Isa::Ps5.lower(&p, &options()), Err(LowerError::Unsupported(s)) if s.contains("V_PK_ADD_F16") && s.contains("DX10_CLAMP"))
    );
}

#[test]
fn mixed_precision_is_not_two_half_operations() {
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0xcc20_000a, 0x0418_0902]]))
        .unwrap();
    assert!(
        matches!(Isa::Ps5.lower(&p, &options()), Err(LowerError::Unsupported(s)) if s.starts_with("V_FMA_MIX_F32"))
    );
}

#[test]
fn packed_half_pixel_exports() {
    let o = Options::graphics(Stage::Pixel, 3, 0x300);
    let mut abi = [0; ABI_WORDS as usize];
    let start = ABI_USER_SGPR as usize;
    abi[start..start + 3].copy_from_slice(&[A, B, C]);
    let inv = Invocation {
        abi,
        mem: vec![0; 4],
        inputs: vec![(builtin(1, 15), vec![0, 0, 0, 0x3f80_0000])],
        outputs: vec![(out_loc(0), 4)],
    };
    for (op, expected) in CASES {
        let code = prog(&[
            vop1(1, 2, 0),
            packed(op, v(2), 1, 2),
            exp(0, 15, true, true, [2; 4]),
        ]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let shader = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&shader);
        let out = execute_module(&shader, &o, &inv, [0; 3], 0);
        assert_eq!(out.outputs[0], [expected; 4]);
        if let Some(dir) = std::env::var_os("RELIFT_PACKED_PIXEL_FIXTURE") {
            let file = std::path::PathBuf::from(dir).join(format!("packed-{op}.spv"));
            let bytes = shader
                .into_iter()
                .flat_map(u32::to_le_bytes)
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&file, &bytes).unwrap();
        }
    }
}
