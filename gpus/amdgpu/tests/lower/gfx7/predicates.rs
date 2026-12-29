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
    let wide = op & 32 != 0;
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
                let x = source(
                    (f32::from_bits(a) as f64).to_bits(),
                    abs & 1 != 0,
                    neg & 1 != 0,
                );
                let y = source(
                    (f32::from_bits(b) as f64).to_bits(),
                    abs & 2 != 0,
                    neg & 2 != 0,
                );
                expected((op & 15) as usize, x, y)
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

#[test]
fn compare_flags() {
    for (flag, mask, result) in [
        (251, 0, u32::MAX),
        (251, 1 << 63, 0),
        (252, 0, 0),
        (253, 0, u32::MAX),
    ] {
        let w = vec![
            0xbeea0404,
            0xbe8824c1,
            0xd048000c,
            (128 << 9) | flag,
            0xbefe0408,
            0x7e04020c,
            0x7e06020d,
            0x7e08020c,
            0x7e0a020d,
        ];
        super::lane::check(w, mask, 0, |_| [result; 4]);
    }
    for pair in [
        [4, 6],
        [4, 255],
        [254, 128],
        [251, 128],
        [253, 128],
        [5, 128],
        [511, 128],
    ] {
        assert!(compute_wave(&[0xd048000c, pair[0] | (pair[1] << 9), 0xbf810000]).is_err());
    }
}

#[test]
fn compare_inputs() {
    for code in 0..64 {
        let wide = code & 32 != 0;
        let one: u32 = if wide { 0x3ff00000 } else { 0x3f800000 };
        let two = 0x40000000;
        let scalar = if wide { 4 } else { 5 };
        for (long, a, b, x, y) in [
            (false, scalar, 258, 1., 2.),
            (false, 243, 258, -1., 2.),
            (false, 255, 258, 2., 2.),
            (true, scalar, 258, 1., 2.),
            (true, 258, scalar, 2., 1.),
            (true, 242, 245, 1., -2.),
            (true, 128, 193, 0., f64::NAN),
        ] {
            let mut w = vec![0xbe88047e, 0x7e040204, 0x7e060206];
            if !wide {
                w.push(0x7e040206);
            }
            if long {
                w.extend([0xd000006a | (code << 17), a | (b << 9)]);
            } else {
                w.push(0x7c000000 | (code << 17) | a | ((b - 256) << 9));
                if a == 255 {
                    w.push(two);
                }
            }
            w.extend([
                0xbe8a047e, 0xbefe0408, 0x7e04026a, 0x7e06026b, 0x7e08020a, 0x7e0a020b,
            ]);
            let bits = if expected((code & 15) as usize, x, y) {
                u32::MAX
            } else {
                0
            };
            let exec = if code & 16 != 0 { bits } else { u32::MAX };
            super::lane::check(w, u64::from(one) << 32, two, |_| [bits, bits, exec, exec]);
        }
    }
}

#[test]
fn explicit_exec_destination() {
    let incoming = 0x8000001f00000025u64;
    let expected = incoming & ((1u64 << 37) - 1);
    for op in [0x21, 0x31, 0x61, 0x71] {
        let mut w = vec![
            0x7e020206,
            0x7e040204,
            0x7e060206,
            0xbe88047e,
            0xbefe0404,
            0xd000007e | (op << 17),
            0x20500,
        ];
        let mut bad = w.clone();
        bad.remove(4);
        bad.extend([0x7e0c0300, 0xbefe0408, 0x7e040306, 0xbf810000]);
        assert!(
            compute_wave(&bad)
                .unwrap_err()
                .contains("undefined vector source")
        );
        w.extend([
            0xbe8a047e, 0xbefe0408, 0x7e04020a, 0x7e06020b, 0x7e08020a, 0x7e0a020b,
        ]);
        super::lane::check(w, incoming, 0x3ff00000, |_| {
            [
                expected as u32,
                (expected >> 32) as u32,
                expected as u32,
                (expected >> 32) as u32,
            ]
        });
    }
}

#[test]
fn signaling_masks() {
    let single = [
        (0xbf800000, 0, 0x40000000),
        (0x40000000, 0, 0xbf800000),
        (0x80000000, 0, 0),
        (0x7fc12345, 0, 0x3f800000),
        (0x3f800000, 0, 0x7f812345),
    ];
    let double = [
        (0x3ff00000, 32, 0x3ff00000),
        (0xbff00000, 31, 0xbff00000),
        (0x80000000, 0, 0),
        (0x7ff80000, 0, 0x3ff00000),
        (0x3ff00000, 1, 0x7ff00000),
    ];
    for op in 64..128 {
        let cases = if op & 32 == 0 { &single } else { &double };
        run(op, false, 0, 0, cases);
        run(op, true, 0, 0, cases);
        run(op, true, op & 3, (op >> 2) & 3, &cases[..2]);
    }
}

#[test]
fn sopk_results() {
    for imm in [0u32, 2, 3, 0x7fff, 0x8000, 0xffff] {
        for value in [
            0u32,
            2,
            3,
            4,
            0xffff,
            0x10000,
            0x40000000,
            0x80000000,
            u32::MAX,
        ] {
            let w = vec![
                0xb7060000 | imm,
                0x7e040206,
                0x7e0602fd,
                0xb8060000 | imm,
                0x7e080206,
                0x7e0a02fd,
            ];
            let bit = u32::from(value <= imm);
            super::lane::check(w, 0, value, |_| {
                [value, bit, value.wrapping_mul(imm as i16 as u32), bit]
            });
        }
    }
}

#[test]
fn invalid_status() {
    for code in [1, 17, 33, 49, 65, 81, 97, 113] {
        let wide = code & 32 != 0;
        let (snan, qnan, infinity) = if wide {
            (0xfff01234, 0x7ff81234, 0x7ff00000)
        } else {
            (0xff801234, 0x7fc01234, 0x7f800000)
        };
        for (bits, active, invalid) in [
            (snan, 1u64 << 63, true),
            (qnan, 1, code & 64 != 0),
            (snan, 0, false),
            (infinity, 1, false),
            (0, u64::MAX, false),
        ] {
            for long in [false, true] {
                let mut w = vec![0xbe88047e, 0x7e020206, 0xb90a0003, 0xbefe0404];
                let src = if wide { 256 } else { 257 };
                if long {
                    w.extend([0xd000026a | (code << 17), 0x40000000 | (src << 9) | 128]);
                } else {
                    w.push(0x7c000080 | (code << 17) | ((src - 256) << 9));
                }
                w.extend([
                    0xb90b0003, 0xbefe0408, 0xd004006a, 0x10080, 0xb90c0003, 0x7c8200ff,
                    0x7fc01234, 0xb90d0003, 0x7e04020a, 0x7e06020b, 0x7e08020c, 0x7e0a020d,
                ]);
                super::lane::check(w, active, bits, |_| {
                    [0, u32::from(invalid), u32::from(invalid), 1]
                });
            }
        }
    }
}
