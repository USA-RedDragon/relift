use crate::common::*;
use relift_gpu_amdgpu::lower::{
    ABI_BINDING, ABI_WORDS, MEMORY_BINDING, Options, Stage, lower_pixel_snapshot,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::{Memory, Module, Run};

pub(super) fn shader(words: Vec<u32>) -> Result<Vec<u32>, String> {
    snapshot_mode(words, None, 0xc0, false)
}

fn snapshot_mode(
    words: Vec<u32>,
    dx10: Option<bool>,
    mode: u8,
    ieee: bool,
) -> Result<Vec<u32>, String> {
    let code = prog(&[
        vec![0xf42c_0402, 0xfa00_0010],
        vop1(1, 2, 16),
        vop1(1, 3, 17),
        vop1(1, 4, 18),
        words,
        exp(0, 15, true, true, [2; 4]),
    ]);
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 0, 0);
    o.float_mode = mode;
    o.ieee = ieee;
    o.dx10_clamp = dx10;
    lower_pixel_snapshot(&program, &o).map_err(|e| e.to_string())
}

fn run(shader: &[u32], words: [u32; 3]) -> u32 {
    run_snapshot(shader, words, &[])
}

pub(super) fn run_snapshot(shader: &[u32], words: [u32; 3], table: &[u32]) -> u32 {
    let module = Module::parse(shader);
    let mut env = env();
    env.uniforms.insert((1, ABI_BINDING), 0x10000);
    env.uniforms.insert((1, MEMORY_BINDING), 0x18000);
    env.uniforms.insert((1, 7), 0x20000);
    env.io.insert(out_loc(0), 0x30000);
    let mut snapshot = vec![0; 512];
    for (chunk, word) in snapshot.as_chunks_mut::<4>().0.iter_mut().zip(words) {
        *chunk = word.to_le_bytes();
    }
    let mut regions = vec![
        (0x10000, vec![0; ABI_WORDS as usize * 4]),
        (0x18000, vec![0; 16]),
        (0x20000, snapshot),
        (0x30000, vec![0xaa; 16]),
    ];
    if !table.is_empty() {
        env.uniforms.insert((1, 2), 0x40000);
        regions.push((
            0x40000,
            table.iter().flat_map(|w| w.to_le_bytes()).collect(),
        ));
    }
    let mut run = Run::new(&module, &env, Memory { regions });
    run.main();
    run.mem.read(0x30000, 4) as u32
}

fn mix(sel: u32, hi: u32, abs: u32, neg: u32, c: u32) -> Vec<u32> {
    vec![
        0xcc20_0002 | sel << 11 | abs << 8 | (hi & 4) << 12,
        v(2) | v(3) << 9 | c << 18 | (hi & 3) << 27 | neg << 29,
    ]
}

#[test]
fn snapshot_mad_literal_clamp() {
    let mad = |mask: u32, bits| {
        let mut src = [v(2), v(3), v(4)];
        for (k, reg) in src.iter_mut().enumerate() {
            if mask & (1 << k) != 0 {
                *reg = 255;
            }
        }
        let mut words = vec![0xd541_8002, src[0] | src[1] << 9 | src[2] << 18];
        if mask != 0 {
            words.push(bits);
        }
        words
    };
    for dx10 in [false, true] {
        let compile = |code| snapshot_mode(code, Some(dx10), 0xc0, false).unwrap();
        let plain = compile(mad(0, 0));
        for (a, c) in [
            (f32::from_bits(0x7fc0_4321), 0.0),
            (-2.0, 0.0),
            (2.0, 0.0),
            (0.0, 0.0),
            (-0.0, -0.0),
            (f32::from_bits(0x3f00_4321), 0.0),
        ] {
            let inputs = [a, 1.0, c].map(f32::to_bits);
            let literal = compile(mad(1, inputs[0]));
            spirv_val(&literal);
            let actual = run(&literal, [0, inputs[1], inputs[2]]);
            assert_eq!(actual, run(&plain, inputs));
            if a.is_nan() && !dx10 {
                assert!(f32::from_bits(actual).is_nan());
            } else {
                let expected = if a > 0.0 { a.min(1.0) } else { 0.0 };
                assert_eq!(actual, expected.to_bits());
            }
        }
        for mask in 1..=7 {
            let bits = 0x3e80_1234;
            let mut inputs = [0.5f32.to_bits(); 3];
            let literal = compile(mad(mask, bits));
            let actual = run(&literal, inputs);
            for (k, reg) in inputs.iter_mut().enumerate() {
                if mask & (1 << k) != 0 {
                    *reg = bits;
                }
            }
            assert_eq!(actual, run(&plain, inputs), "literal mask {mask}");
        }
    }
    let words = mad(1, 0x3f00_1234);
    assert!(shader(words.clone()).unwrap_err().contains("CLAMP"));
    for (mode, ieee) in [(0xf0, false), (0xc0, true)] {
        assert!(snapshot_mode(words.clone(), Some(true), mode, ieee).is_err());
    }
    for (index, extra) in [(0, 1 << 8), (1, 1 << 29), (1, 1 << 27)] {
        let mut literal = words.clone();
        let mut plain = mad(0, 0);
        literal[index] |= extra;
        plain[index] |= extra;
        let a = Isa::Ps5.decode(&literal).unwrap();
        let b = Isa::Ps5.decode(&plain).unwrap();
        for field in ["ABS", "NEG", "OMOD", "CLAMP"] {
            assert_eq!(a.field(field), b.field(field));
        }
        assert!(snapshot_mode(literal, Some(true), 0xc0, false).is_err());
    }
    let mut trailing = mad(0, 0);
    trailing.push(0x3f00_1234);
    let decoded = Isa::Ps5.decode(&trailing).unwrap();
    assert_eq!(decoded.encoding().name, "ENC_VOP3");
    assert_eq!(decoded.words(), 2);
}

#[test]
fn ps5_pixel_log_exp_shared_table() {
    use relift_gpu_nv::spirv::op;
    let spv = shader([vop1(39, 2, v(2)), vop1(37, 2, v(2))].concat()).unwrap();
    spirv_val(&spv);
    let mut words = &spv[5..];
    let mut tables = Vec::new();
    while !words.is_empty() {
        let (ins, rest) = words.split_at((words[0] >> 16) as usize);
        if ins[0] as u16 == op::DECORATE && ins[2..] == [33, 2] {
            tables.push(ins[1]);
        }
        words = rest;
    }
    assert_eq!(tables.len(), 1, "missing shared pixel LOG/EXP binding");
}

#[test]
fn fma_mix_snapshot_reads_before_alias_write() {
    let spv = shader(mix(3, 3, 0, 2, v(4))).expect("snapshot needs V_FMA_MIX_F32");
    spirv_val(&spv);
    assert_eq!(
        run(&spv, [0x4000_bc00, 0x4200_bc00, 0x3f80_0000]),
        0xc0a0_0000
    );
}

fn product(left: u32, half: u32, add: u32) -> u32 {
    let decode = |word: u32, width: u32, bias: i32| {
        let e = (word >> width) as i32;
        let f = word & ((1 << width) - 1);
        if e == 0 && width == 23 || word == 0 {
            (0_i128, 0)
        } else {
            (
                i128::from(f | (u32::from(e != 0) << width)),
                e.max(1) - bias - width as i32,
            )
        }
    };
    let (a, ea) = decode(left, 23, 127);
    let (b, eb) = decode(half, 10, 15);
    let (c, ec) = decode(add & 0x7fff_ffff, 23, 127);
    let c = if add >> 31 != 0 { -c } else { c };
    let ep = ea + eb;
    let (n, scale) = if c == 0 {
        (a * b, ep)
    } else if a * b == 0 {
        (c, ec)
    } else {
        let base = ep.min(ec);
        assert!((ep - ec).abs() < 80);
        (((a * b) << (ep - base)) + (c << (ec - base)), base)
    };
    let sign = u32::from(n < 0) << 31;
    let n = n.unsigned_abs();
    if n == 0 {
        return 0;
    }
    let exponent = 127 - n.leading_zeros() as i32 + scale;
    if exponent < -126 {
        return sign;
    }
    let shift = exponent - 23 - scale;
    let significand = if shift <= 0 {
        n << -shift
    } else {
        let count = n >> shift;
        let rem = n - (count << shift);
        let midpoint = 1_u128 << (shift - 1);
        count + u128::from(rem > midpoint || rem == midpoint && count & 1 == 1)
    };
    let word = (((exponent + 126) as u32) << 23) + significand as u32;
    sign | word.min(0x7f80_0000)
}

#[test]
fn fma_mix_single_round_exact_dyadics() {
    let spv = shader(mix(0, 2, 3, 0, v(4))).unwrap();
    spirv_val(&spv);
    if let Some(file) = std::env::var_os("RELIFT_MIX_PIXEL_FIXTURE") {
        let bytes = spv.iter().flat_map(|v| v.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(std::path::Path::new(&file), &bytes).unwrap();
    }
    for [a, b, c] in [
        [0x3f80_0001, 0x3c01, 0xbf80_2001],
        [0x3f80_0000, 0x3c00, 0x3380_0000],
        [0x3f80_0001, 0x3c00, 0x3380_0000],
        [0x3f80_0000, 1, 0],
        [0x3f80_0000, 0x3ff, 0],
        [0x007f_ffff, 0x7bff, 0],
        [0x0080_0000, 0x3800, 0],
        [0x00ff_ffff, 0x3800, 0],
        [0x0100_0000, 0x3800, 0],
        [0x0080_0000, 0x3800, 0x8080_0000],
        [0x0080_0000, 0x3c00, 1],
        [0x7f7f_ffff, 0x4000, 0],
        [0x7f7f_ffff, 0x4000, 0xff7f_ffff],
    ] {
        let actual = run(&spv, [a | 0x8000_0000, b | 0x7c00_8000, c]);
        assert_eq!(actual, product(a, b, c), "{a:x} {b:x} {c:x}");
    }
}

#[test]
fn fma_mix_checked_controls_only() {
    let mut clamp = mix(0, 3, 0, 0, v(4));
    clamp[0] |= 1 << 15;
    let mut reserved = mix(0, 3, 0, 0, v(4));
    reserved[0] |= 1 << 23;
    let mut scalar = mix(0, 3, 0, 0, v(4));
    scalar[1] &= !511;
    let mut rhs = mix(0, 3, 0, 0, v(4));
    rhs[1] &= !(511 << 9);
    let mut literal = mix(0, 3, 0, 4, 255);
    literal.push(0x3f80_0000);
    for words in [
        clamp,
        reserved,
        scalar,
        rhs,
        literal,
        mix(4, 3, 0, 0, v(4)),
        mix(1, 2, 3, 0, v(4)),
        mix(0, 0, 0, 4, 242),
        mix(0, 7, 0, 0, v(4)),
        mix(0, 3, 1, 0, v(4)),
        mix(0, 2, 7, 2, v(4)),
        mix(0, 3, 0, 1, v(4)),
        mix(0, 3, 0, 4, 0),
        mix(0, 3, 0, 4, 251),
        mix(0, 3, 0, 0, 242),
    ] {
        assert!(shader(words).unwrap_err().contains("V_FMA_MIX_F32"));
    }
}

#[test]
fn fma_mix_special_bits() {
    let spv = shader(mix(3, 3, 0, 2, v(4))).unwrap();
    for (a, b, c, want) in [
        (0x7e11_u32, 0x7c22_u32, 0x7fc3_3333, 0x7fc2_2000),
        (0x3c00, 0x7c22, 0x7fc3_3333, 0xff84_4000),
        (0x3c00, 0x3c00, 0xff83_3333, 0xff83_3333),
        (0x7c00, 0, 0x7f83_3333, 0xffc0_0000),
        (0, 0x7c00, 0, 0xffc0_0000),
        (0x7c00, 0x3c00, 0x7f80_0000, 0xffc0_0000),
        (0x7c00, 0x3c00, 0, 0xff80_0000),
        (0xbc00, 0x7c00, 0, 0x7f80_0000),
        (0, 0x3c00, 0xff80_0000, 0xff80_0000),
        (0, 0x3c00, 0x8000_0001, 0x8000_0000),
        (0, 0x3c00, 0, 0),
        (0x3c00, 0x3c00, 0x3f80_0000, 0),
    ] {
        assert_eq!(run(&spv, [a << 16, b << 16, c]), want);
    }
    let abs = shader(mix(2, 2, 7, 0, v(4))).unwrap();
    assert_eq!(
        run(&abs, [0xbf80_0000, 0xfc22_0000, 0xffc3_3333]),
        0x7f84_4000
    );
    assert_eq!(
        run(&abs, [0xbf80_0000, 0xbc00_0000, 0xff83_3333]),
        0x7f83_3333
    );
}

#[test]
fn fma_mix_inline_and_pair_selectors() {
    for hi in 1..=3 {
        for sel in 0..=3 {
            if sel & !hi != 0 {
                continue;
            }
            let spv = shader(mix(sel, hi, 0, 4, 242)).unwrap();
            let a = if hi & 1 == 0 {
                0x4000_0000
            } else {
                0x4400_4000
            };
            let b = if hi & 2 == 0 {
                0x4040_0000
            } else {
                0x4500_4200
            };
            let expected = [5.0_f32, 11.0, 9.0, 19.0][sel as usize];
            assert_eq!(run(&spv, [a, b, 0]), expected.to_bits());
        }
    }
}
