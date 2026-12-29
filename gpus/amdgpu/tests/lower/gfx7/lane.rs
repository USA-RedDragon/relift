use super::super::common::{Invocation, spirv_val};
use super::wave;
use relift_gpu_amdgpu::gfx7::compute_wave;
use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};

pub(super) fn check(
    mut words: Vec<u32>,
    mask: u64,
    index: u32,
    expected: impl Fn(u32) -> [u32; 4],
) {
    words.extend([0xe0782000, 0x80000200, 0xbf8c0000, 0xbf810000]);
    let spv = compute_wave(&words).unwrap();
    spirv_val(&spv);
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    let mut abi = [0; ABI_WORDS as usize];
    abi[..7].copy_from_slice(&[
        0x10000,
        16 << 16,
        64,
        0x77fac,
        mask as u32,
        (mask >> 32) as u32,
        index,
    ]);
    abi[ABI_MEMORY_BASE as usize] = 0x10000;
    let inv = Invocation {
        abi,
        mem: vec![0xdeadbeef; 256],
        inputs: vec![],
        outputs: vec![],
    };
    let got = wave::run(&spv, &opts, &inv);
    assert_eq!(got.abi[ABI_FAULT as usize], 0);
    for (lane, row) in got.mem.as_chunks::<4>().0.iter().enumerate() {
        assert_eq!(
            *row,
            expected(lane as u32),
            "lane {lane}, mask {mask:x}, index {index}"
        );
    }
}

fn inst(w: &mut Vec<u32>, long: bool, op: u32, dst: u32, x: u32, y: u32, z: u32) {
    if long {
        w.extend([0xd0000000 | (op << 17) | dst, x | (y << 9) | (z << 18)]);
    } else if op == 0x182 {
        w.push(0x7e000400 | (dst << 17) | x);
    } else {
        w.push(((op & 63) << 25) | (dst << 17) | ((y & 255) << 9) | x);
    }
}

#[test]
fn lane_transfers() {
    for long in [false, true] {
        for (select, index) in [
            (6, 0),
            (6, 63),
            (6, 64),
            (6, 65),
            (6, u32::MAX),
            (124, 64),
            (124, 65),
            (124, u32::MAX),
            (128, 0),
            (191, 63),
            (192, 64),
            (124, 32),
            (124, 127),
            (159, 31),
        ] {
            for mask in [0u64, 1 << 33, 0x8000000080000000, u64::MAX] {
                let mut w = vec![0x7e040300, 0xbe88047e];
                if select == 124 {
                    w.push(0xbefc0306);
                }
                w.push(0xbefe0404);
                inst(&mut w, long, 0x101, 10, 0x102, select, 0);
                inst(&mut w, long, 0x182, 11, 0x102, 0, 0);
                inst(&mut w, long, 0x102, 2, 193, select, 0);
                inst(&mut w, long, 0x101, 12, 0x102, select, 0);
                w.extend([0xbefe0408, 0x7e06020a, 0x7e08020b, 0x7e0a020c]);
                let target = index & 63;
                check(w, mask, index, |lane| {
                    [
                        if lane == target { u32::MAX } else { lane },
                        target,
                        mask.trailing_zeros() & 63,
                        u32::MAX,
                    ]
                });
            }
        }
    }
}

#[test]
fn mask_sign_bits() {
    let mask = 0x8000000180000001u64;
    let bits = 0xffc01234;
    for abs in 0..4 {
        for neg in 0..4 {
            let mut w = vec![0x7e020206];
            for dst in 2..6 {
                w.extend([0xd2000000 | (abs << 8) | dst, 0x00120300 | (neg << 29)]);
            }
            check(w, mask, bits, |lane| {
                let src = if mask >> lane & 1 == 0 { 1 } else { 2 };
                let raw = if src == 1 { lane } else { bits };
                let mag = if abs & src != 0 {
                    raw & 0x7fffffff
                } else {
                    raw
                };
                [if neg & src != 0 {
                    mag ^ 0x80000000
                } else {
                    mag
                }; 4]
            });
        }
    }
}

#[test]
fn lane_stops() {
    for word in [0x02143efe, 0x7e1404fe, 0x000400fe, 0x460400fe] {
        let err = compute_wave(&[word, 0xbf810000]).unwrap_err();
        assert!(err.contains("LDS_DIRECT"));
    }
    for code in [0x101, 0x102, 0x123, 0x124, 0x182] {
        assert!(compute_wave(&[0xd0000102 | (code << 17), 0x100, 0xbf810000]).is_err());
    }
}

#[test]
fn lane_masks() {
    for long in [false, true] {
        for mask in [0u64, 0x8000000180000001, 0x55555555aaaaaaaa, u64::MAX] {
            let mut w = vec![
                0x7e020206, 0x7e040300, 0x7e060300, 0x7e080300, 0x7e0a0300, 0xbeea0404, 0xbe88047e,
            ];
            inst(&mut w, long, 0x100, 4, 0x100, 0x101, 4);
            w.push(0xbefe0404);
            inst(&mut w, long, 0x123, 2, 6, 0x100, 0);
            inst(&mut w, long, 0x124, 3, 6, 0x100, 0);
            inst(&mut w, long, 0x100, 5, 0x101, 0x100, 106);
            w.push(0xbefe0408);
            let bits = 0xb5a54321u32;
            check(w, mask, bits, |lane| {
                let prior = (1u64 << lane) - 1;
                if mask >> lane & 1 == 0 {
                    return [lane; 4];
                }
                [
                    lane + (prior as u32 & bits).count_ones(),
                    lane + ((prior >> 32) as u32 & bits).count_ones(),
                    bits,
                    lane,
                ]
            });
        }
    }
}

#[test]
fn lds_direct() {
    for (kind, value) in [
        (0, 0x81),
        (1, 0x8281),
        (2, 0xabcd8281),
        (4, 0xffffff81),
        (5, 0xffff8281),
    ] {
        for offset in [0, 508] {
            let words = vec![
                0x7e020206,
                0xbe88047e,
                0xbefe0404,
                0xbefc03ff,
                512,
                0xd8340000 | offset,
                0x100,
                0xbf8c0000,
                0xbefe0408,
                0xbefc03ff,
                (kind << 16) | offset,
                0x7e0402fe,
                0x7e060300,
                0x7e080206,
                0x7e0a02fe,
            ];
            check(words, 1, 0xabcd8281, |lane| {
                [value, lane, 0xabcd8281, value]
            });
        }
    }
}
#[test]
fn lds_guards() {
    use relift_gpu_amdgpu::lower::fault;
    for (active, limit, addr, m0, expected) in [
        (0, 512, 0, 0x20000, 0),
        (3, 512, 0, 0x20000, fault::LDS_CONFLICT),
        (1, 512, 0, 0x20004, fault::LDS_UNINITIALIZED),
        (1, 512, 0, 0x20002, fault::LDS_BOUNDS),
        (1, 512, 0, 0x20200, fault::LDS_BOUNDS),
        (1, 512, 0, 0x30000, fault::RESOURCE),
        (1, 512, 0, 0x60000, fault::RESOURCE),
        (
            1,
            511,
            508,
            0x201fc,
            fault::LDS_BOUNDS | fault::LDS_UNINITIALIZED,
        ),
        (1, 1024, 512, 0x20200, fault::LDS_BOUNDS),
        (1, 512, 3, 0x20003, fault::LDS_BOUNDS),
    ] {
        let words = [
            0x7e020206, 0xbefe0404, 0xbefc03ff, limit, 0xd8340000, 1, 0xbf8c0000, 0xbefc03ff, m0,
            0x7e0402fe, 0xbf810000,
        ];
        let spv = compute_wave(&words).unwrap();
        spirv_val(&spv);
        let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
        opts.wave64 = true;
        let mut abi = [0; ABI_WORDS as usize];
        abi[4..7].copy_from_slice(&[active, 0, addr]);
        let inv = Invocation {
            abi,
            mem: vec![0; 256],
            inputs: vec![],
            outputs: vec![],
        };
        let got = wave::run(&spv, &opts, &inv);
        assert_eq!(
            got.abi[ABI_FAULT as usize], expected,
            "mask {active} limit {limit} addr {addr} M0 {m0:x}"
        );
    }
    for (body, reason) in [
        (&[0xd8340000, 0][..], "requires M0"),
        (&[0x7e0402fe], "requires DS_WRITE_B32"),
        (
            &[0xbefc03ff, 512, 0xd8340000, 0, 0x7e0402fe],
            "requires S_WAITCNT",
        ),
        (
            &[0xbefc03ff, 512, 0xd8340000, 0x10000],
            "invalid DS_WRITE_B32",
        ),
    ] {
        let mut w = body.to_vec();
        w.push(0xbf810000);
        assert!(compute_wave(&w).unwrap_err().contains(reason));
    }
}

#[test]
fn integer_cmpx_flags_and_direct() {
    for (word, reason) in [
        (0x7d2400fb, "unsupported integer selector"),
        (0x7d2400fd, "unsupported integer selector"),
        (0x7d6400fe, "64-bit integer compare with LDS_DIRECT"),
        (0x7d2400fe, "requires DS_WRITE_B32"),
    ] {
        assert!(
            compute_wave(&[word, 0xbf810000])
                .unwrap_err()
                .contains(reason)
        );
    }
    for base in [0x90, 0xb0, 0xd0, 0xf0] {
        for src in [251, 252, 253, 254] {
            if src == 254 && base & 32 != 0 {
                continue;
            }
            for long in [false, true] {
                let mut words = vec![0x7e020205, 0xbe88047e, 0xbeea0404, 0xb7060003];
                if src == 254 {
                    words.extend([
                        0x7e040206, 0xbefe0404, 0xbefc03ff, 512, 0xd8340000, 0x200, 0xbf8c0000,
                        0xbefe0408, 0xbefc03ff, 0x20000,
                    ]);
                }
                let op = base + 2;
                let dst = if long { 12 } else { 106 };
                if long {
                    let args = if src == 254 {
                        src | (256 << 9)
                    } else {
                        256 | (src << 9)
                    };
                    words.extend([0xd0000000 | (op << 17) | dst, args]);
                } else {
                    words.push(0x7c000000 | (op << 17) | src);
                }
                words.extend([
                    0xbe8a047e,
                    0xbefe0408,
                    0x7e040200 | dst,
                    0x7e060200 | (dst + 1),
                    0x7e08020a,
                    0x7e0a020b,
                ]);
                let value = match src {
                    251 | 253 => 2,
                    252 => 1,
                    _ => 8,
                };
                check(words, u64::from(src == 254), 3, |_| [value, 0, value, 0]);
            }
        }
    }
}
