use super::super::common::{Invocation, spirv_val};
use super::wave;
use relift_gpu_amdgpu::gfx7::compute_wave;
use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};

fn source(bits: u64, abs: bool, neg: bool) -> f64 {
    let x = f64::from_bits(bits);
    let x = if abs { x.abs() } else { x };
    if neg { -x } else { x }
}

fn expected(pred: usize, x: f64, y: f64) -> bool {
    let unordered = x.is_nan() || y.is_nan();
    let lg = x != y && !unordered;
    let ordered = [false, x < y, x == y, x <= y, x > y, lg, x >= y, !unordered];
    if pred < 8 {
        ordered[pred]
    } else {
        !ordered[15 - pred]
    }
}

fn run(op: u32, long: bool, abs: u32, neg: u32, cases: &[(u32, u32, u32)]) {
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    let mut words = vec![0x7e020204, 0x7e040205, 0x7e060206, 0xbe88047e];
    let dst = if long { 12 } else { 106 };
    let wide = op >= 32;
    if long {
        let args = if wide { 0x20500 } else { 0x20701 };
        words.extend([
            0xd0000000 | (op << 17) | (abs << 8) | dst,
            args | (neg << 29),
        ]);
    } else {
        let args = if wide { 0x500 } else { 0x701 };
        words.push(0x7c000000 | (op << 17) | args);
    }
    words.extend([
        0xbe8a047e,
        0xbefe0408,
        0x7e040200 | dst,
        0x7e060200 | (dst + 1),
        0x7e08020a,
        0x7e0a020b,
        0xe0782000,
        0x80000200,
        0xbf8c0000,
        0xbf810000,
    ]);
    let spv = compute_wave(&words).unwrap();
    spirv_val(&spv);
    for &(a, lo, b) in cases {
        let mut abi = [0; ABI_WORDS as usize];
        abi[..7].copy_from_slice(&[0x10000, 16 << 16, 64, 0x77fac, a, lo, b]);
        abi[ABI_MEMORY_BASE as usize] = 0x10000;
        let inv = Invocation {
            abi,
            mem: vec![0xdeadbeef; 256],
            inputs: vec![],
            outputs: vec![],
        };
        let got = wave::run(&spv, &opts, &inv);
        assert_eq!(got.abi[ABI_FAULT as usize], 0);
        let mut mask = 0u64;
        for lane in 0..64 {
            let bit = if wide {
                let x = source((u64::from(a) << 32) | lane, abs & 1 != 0, neg & 1 != 0);
                let y = source(
                    (u64::from(b) << 32) | u64::from(lo),
                    abs & 2 != 0,
                    neg & 2 != 0,
                );
                expected((op & 15) as usize, x, y)
            } else {
                f32::from_bits(a).is_nan() || f32::from_bits(b).is_nan()
            };
            mask |= u64::from(bit) << lane;
        }
        let exec = if op & 16 == 0 { u64::MAX } else { mask };
        let record = [
            mask as u32,
            (mask >> 32) as u32,
            exec as u32,
            (exec >> 32) as u32,
        ];
        assert_eq!(
            got.mem,
            record.repeat(64),
            "{op:x} {long} {abs} {neg} {a:x} {lo:x} {b:x}"
        );
    }
}

#[test]
fn double_masks() {
    let cases = [
        (0x3ff00000, 32, 0x3ff00000),
        (0xbff00000, 31, 0xbff00000),
        (0x80000000, 0, 0),
        (0x800fffff, 0xffffffff, 0x000fffff),
        (0xfff00000, 0, 0x7ff00000),
        (0x3ff00000, 0, 0x40000000),
        (0x3ff00000, 0, 0x7ff81234),
        (0x7ff01234, 0, 0x3ff00000),
        (0x7ff81234, 0, 0x7ff81234),
        (0x7ff81234, 0, 0x3ff00000),
        (0x3ff00000, 0, 0x7ff01234),
        (0x7ff01234, 0, 0x7ff81234),
    ];
    for op in 32..64 {
        run(op, false, 0, 0, &cases);
        run(op, true, 0, 0, &cases);
    }
    for abs in 0..4 {
        for neg in 0..4 {
            run(0x31, true, abs, neg, &cases[..2]);
        }
    }
}

#[test]
fn unordered_single_masks() {
    let cases = [
        (0x3f800000, 0, 0x40000000),
        (0x3f800000, 0, 0x7fc12345),
        (0x7f812345, 0, 0x3f800000),
        (0x7fc12345, 0, 0x7fc12345),
        (0x7fc12345, 0, 0x3f800000),
        (0x3f800000, 0, 0x7f812345),
        (0x7f812345, 0, 0x7fc12345),
    ];
    for op in [8, 24] {
        for long in [false, true] {
            run(op, long, 0, 0, &cases);
        }
    }
}
