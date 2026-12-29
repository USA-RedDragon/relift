//! Vector memory: GLOBAL and MUBUF loads and stores of dwords, bytes and
//! shorts in the known-answer memory window, with EXEC, the address forms
//! and the raw buffer range check (ISA §8.1.5, §9.4).

use crate::common::*;
use relift_gpu_amdgpu::lower::{KAT_MEMORY_BYTES, fault};

/// Memory word `k` starts as `0xa000_0000 | k`.
fn wave_with_memory() -> Wave {
    let mut w = Wave::new();
    for (k, m) in w.mem.iter_mut().enumerate() {
        *m = 0xa000_0000 | k as u32;
    }
    w
}

#[test]
fn ps5_global_x2_atomic_exchange_writes_both_words_and_preserves_old_pair() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{ABI_BINDING, ABI_FAULT, Lower, MEMORY_BINDING, Options},
    };
    use relift_gpu_spvi::{Memory, group::run_workgroup};

    let o = Options::compute_wave(4, [1, 1, 1], 0, 0);
    let old = 0xabcdef01_23456789u64;
    let operand = 0x81234567_fedcba98u64;
    let sentinel = 0x13579bdf_2468ace0u64;
    for glc in [0, 1] {
        let mut ins = global(80, 6, 0, 4, 0, 0);
        ins[0] |= glc << 16;
        let words = prog(&[
            vop1(1, 4, 2),
            vop1(1, 5, 3),
            vec![vop1(1, 6, 255)[0], sentinel as u32],
            vec![vop1(1, 7, 255)[0], (sentinel >> 32) as u32],
            ins,
            global(28, 0, 0, 6, 0, 8),
            global(28, 0, 0, 7, 0, 12),
        ]);
        let p = Isa::Ps5.decode_all(&words).unwrap();
        let shader = Isa::Ps5.lower(&p, &o).expect("64-bit global exchange");
        spirv_val(&shader);
        let mut e = env();
        e.uniforms.insert((0, ABI_BINDING), 0x10000);
        e.uniforms.insert((0, MEMORY_BINDING), 0x100000);
        let mut mem = Memory {
            regions: vec![(0x10000, vec![0; 512]), (0x100000, vec![0; 16])],
        };
        mem.write(0x10008, 8, operand);
        mem.write(0x100000, 8, old);
        let mut done = run_workgroup(
            &shader,
            &e,
            &Memory { regions: vec![] },
            mem,
            [1, 1, 1],
            1,
            1_000_000,
        )
        .unwrap();
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
        assert_eq!(done.mem.read(0x100000, 8), operand);
        assert_eq!(
            done.mem.read(0x100008, 8),
            if glc == 1 { old } else { sentinel }
        );
    }
}

#[test]
fn ps5_global_x2_integer_ops_cover_wrap_and_signed_order() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{ABI_BINDING, ABI_FAULT, Lower, MEMORY_BINDING, Options},
    };
    use relift_gpu_spvi::{Memory, group::run_workgroup};

    let o = Options::compute_wave(6, [1, 1, 1], 0, 0);
    let cases = [
        (81, 0x8765_4321_0abc_def0u64, 9, 0x8765_4321_0abc_def0u64, 9),
        (
            81,
            0x8765_4321_0abc_def0,
            9,
            0x8765_4320_0abc_def0,
            0x8765_4321_0abc_def0,
        ),
        (82, u64::MAX, 4, 0, 3),
        (83, 2, 5, 0, u64::MAX - 2),
        (85, 1 << 63, 23, 0, 1 << 63),
        (86, 1 << 63, 23, 0, 23),
        (87, 1 << 63, 23, 0, 23),
        (88, 1 << 63, 23, 0, 1 << 63),
        (
            89,
            0x1fe0_1345_ff92_0000,
            0xff00_0000_ff00_ff00,
            0,
            0x1f00_0000_ff00_0000,
        ),
        (
            90,
            0x1fe0_1345_ff92_0000,
            0xff00_0000_ff00_ff00,
            0,
            0xffe0_1345_ff92_ff00,
        ),
        (
            91,
            0x1fe0_1345_ff92_0000,
            0xff00_0000_ff00_ff00,
            0,
            0xe0e0_1345_0092_ff00,
        ),
        (92, 1 << 32, 1 << 32, 0, 0),
        (92, 1 << 32, (1 << 32) + 1, 0, (1 << 32) + 1),
        (93, 0, 1 << 32, 0, 1 << 32),
        (93, 9, 8, 0, 8),
        (93, 1 << 32, 1 << 32, 0, (1 << 32) - 1),
    ];
    let sentinel = 0x1357_9bdf_2468_ace0u64;
    for (opcode, old, value, compare, expected) in cases {
        for glc in [0, 1] {
            let mut ins = global(opcode, 8, 0, 4, 0, 0);
            ins[0] |= glc << 16;
            let words = prog(&[
                vop1(1, 4, 2),
                vop1(1, 5, 3),
                vop1(1, 6, 4),
                vop1(1, 7, 5),
                vec![vop1(1, 8, 255)[0], sentinel as u32],
                vec![vop1(1, 9, 255)[0], (sentinel >> 32) as u32],
                ins,
                global(28, 0, 0, 8, 0, 8),
                global(28, 0, 0, 9, 0, 12),
            ]);
            let p = Isa::Ps5.decode_all(&words).unwrap();
            let shader = Isa::Ps5
                .lower(&p, &o)
                .unwrap_or_else(|e| panic!("GLOBAL X2 opcode {opcode}, GLC {glc}: {e}"));
            spirv_val(&shader);
            let mut e = env();
            e.uniforms.insert((0, ABI_BINDING), 0x10000);
            e.uniforms.insert((0, MEMORY_BINDING), 0x100000);
            let mut mem = Memory {
                regions: vec![(0x10000, vec![0; 512]), (0x100000, vec![0; 16])],
            };
            mem.write(0x10008, 8, value);
            mem.write(0x10010, 8, compare);
            mem.write(0x100000, 8, old);
            let mut done = run_workgroup(
                &shader,
                &e,
                &Memory { regions: vec![] },
                mem,
                [1, 1, 1],
                1,
                1_000_000,
            )
            .unwrap();
            assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
            assert_eq!(
                done.mem.read(0x100000, 8),
                expected,
                "GLOBAL X2 opcode {opcode}, GLC {glc}"
            );
            assert_eq!(
                done.mem.read(0x100008, 8),
                if glc == 1 { old } else { sentinel }
            );
        }
    }
}
#[test]
fn ps5_global_x2_float_ops_match_native_rdna2_edge_values() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{ABI_BINDING, ABI_FAULT, Lower, MEMORY_BINDING, Options},
    };
    use relift_gpu_spvi::{Memory, group::run_workgroup};

    let cases: &[(u32, u8, u64, u64, u64, u64)] = &[
        (
            94,
            0x00,
            0x0000000000000000,
            0x0000000000000000,
            0x0000000000000000,
            0x0000000000000000,
        ),
        (
            94,
            0x00,
            0x0000000000000001,
            0x3ff0000000000000,
            0x0000000000000001,
            0x3ff0000000000000,
        ),
        (
            94,
            0x00,
            0x7ff0000000000001,
            0x12345678aaaaaaaa,
            0x7ff0000000000001,
            0x7ff0000000000001,
        ),
        (
            94,
            0x00,
            0x0000000000000000,
            0x8000000000000000,
            0x8000000000000000,
            0x8000000000000000,
        ),
        (
            94,
            0x00,
            0x0000000000000001,
            0xbff0000000000000,
            0x8000000000000001,
            0xbff0000000000000,
        ),
        (
            94,
            0x00,
            0x0000000000000001,
            0xffffffffffffffff,
            0x0000000000000000,
            0xffffffffffffffff,
        ),
        (
            94,
            0xc0,
            0x0000000000000000,
            0x0000000000000000,
            0x0000000000000000,
            0x0000000000000000,
        ),
        (
            94,
            0xc0,
            0x0000000000000001,
            0x3ff0000000000000,
            0x0000000000000001,
            0x3ff0000000000000,
        ),
        (
            94,
            0xc0,
            0x7ff0000000000001,
            0x12345678aaaaaaaa,
            0x7ff0000000000001,
            0x7ff0000000000001,
        ),
        (
            94,
            0xc0,
            0x0000000000000000,
            0x8000000000000000,
            0x8000000000000000,
            0x8000000000000000,
        ),
        (
            94,
            0xc0,
            0x0000000000000001,
            0xbff0000000000000,
            0x8000000000000001,
            0x0000000000000001,
        ),
        (
            94,
            0xc0,
            0x0000000000000001,
            0xffffffffffffffff,
            0x0000000000000000,
            0x0000000000000001,
        ),
        (
            95,
            0x00,
            0x8000000000000000,
            0x8010000000000000,
            0x8000000000000000,
            0x8010000000000000,
        ),
        (
            95,
            0x00,
            0x0000000000000001,
            0x3ff0000000000000,
            0x0000000000000001,
            0x0000000000000000,
        ),
        (
            95,
            0x00,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
        ),
        (
            95,
            0x00,
            0x7ff0000000000001,
            0x12345678aaaaaaaa,
            0x7ff0000000000001,
            0x7ff8000000000001,
        ),
        (
            95,
            0x00,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
        ),
        (
            95,
            0x00,
            0x8000000000000000,
            0x7ff0000000000000,
            0x0000000000000000,
            0x8000000000000000,
        ),
        (
            95,
            0xc0,
            0x8000000000000000,
            0x8010000000000000,
            0x8000000000000000,
            0x8010000000000000,
        ),
        (
            95,
            0xc0,
            0x0000000000000001,
            0x3ff0000000000000,
            0x0000000000000001,
            0x0000000000000001,
        ),
        (
            95,
            0xc0,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
        ),
        (
            95,
            0xc0,
            0x7ff0000000000001,
            0x12345678aaaaaaaa,
            0x7ff0000000000001,
            0x7ff8000000000001,
        ),
        (
            95,
            0xc0,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
        ),
        (
            95,
            0xc0,
            0x8000000000000000,
            0x7ff0000000000000,
            0x0000000000000000,
            0x8000000000000000,
        ),
        (
            96,
            0x00,
            0x8000000000000000,
            0x8010000000000000,
            0x8000000000000000,
            0x8000000000000000,
        ),
        (
            96,
            0x00,
            0x0000000000000001,
            0x3ff0000000000000,
            0x0000000000000001,
            0x3ff0000000000000,
        ),
        (
            96,
            0x00,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
        ),
        (
            96,
            0x00,
            0x7ff0000000000001,
            0x12345678aaaaaaaa,
            0x7ff0000000000001,
            0x7ff8000000000001,
        ),
        (
            96,
            0x00,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
        ),
        (
            96,
            0x00,
            0x8000000000000000,
            0x7ff0000000000000,
            0x0000000000000000,
            0x7ff0000000000000,
        ),
        (
            96,
            0xc0,
            0x8000000000000000,
            0x8010000000000000,
            0x8000000000000000,
            0x8000000000000000,
        ),
        (
            96,
            0xc0,
            0x0000000000000001,
            0x3ff0000000000000,
            0x0000000000000001,
            0x3ff0000000000000,
        ),
        (
            96,
            0xc0,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
            0x7ff0000000000000,
        ),
        (
            96,
            0xc0,
            0x7ff0000000000001,
            0x12345678aaaaaaaa,
            0x7ff0000000000001,
            0x7ff8000000000001,
        ),
        (
            96,
            0xc0,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
            0x7ff8000000000999,
        ),
        (
            96,
            0xc0,
            0x8000000000000000,
            0x7ff0000000000000,
            0x0000000000000000,
            0x7ff0000000000000,
        ),
    ];
    let sentinel = 0x1357_9bdf_2468_ace0u64;
    for &(opcode, mode, old, value, compare, expected) in cases {
        let mut o = Options::compute_wave(6, [1, 1, 1], 0, 0);
        o.float_mode = mode;
        for glc in [0, 1] {
            let mut ins = global(opcode, 8, 0, 4, 0, 0);
            ins[0] |= glc << 16;
            let words = prog(&[
                vop1(1, 4, 2),
                vop1(1, 5, 3),
                vop1(1, 6, 4),
                vop1(1, 7, 5),
                vec![vop1(1, 8, 255)[0], sentinel as u32],
                vec![vop1(1, 9, 255)[0], (sentinel >> 32) as u32],
                ins,
                global(28, 0, 0, 8, 0, 8),
                global(28, 0, 0, 9, 0, 12),
            ]);
            let p = Isa::Ps5.decode_all(&words).unwrap();
            let shader = Isa::Ps5
                .lower(&p, &o)
                .unwrap_or_else(|e| panic!("GLOBAL X2 opcode {opcode}, GLC {glc}: {e}"));
            let mut e = env();
            e.uniforms.insert((0, ABI_BINDING), 0x10000);
            e.uniforms.insert((0, MEMORY_BINDING), 0x100000);
            let mut mem = Memory {
                regions: vec![(0x10000, vec![0; 512]), (0x100000, vec![0; 16])],
            };
            mem.write(0x10008, 8, value);
            mem.write(0x10010, 8, compare);
            mem.write(0x100000, 8, old);
            let mut done = run_workgroup(
                &shader,
                &e,
                &Memory { regions: vec![] },
                mem,
                [1, 1, 1],
                1,
                1_000_000,
            )
            .unwrap();
            assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
            assert_eq!(
                done.mem.read(0x100000, 8),
                expected,
                "GLOBAL X2 opcode {opcode}, GLC {glc}"
            );
            assert_eq!(
                done.mem.read(0x100008, 8),
                if glc == 1 { old } else { sentinel }
            );
        }
    }
}
#[test]
fn ps5_global_x2_never_partially_writes_a_qword_outside_the_window() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{ABI_BINDING, ABI_FAULT, Lower, MEMORY_BINDING, Options},
    };
    use relift_gpu_spvi::{Memory, group::run_workgroup};

    let o = Options::compute_wave(2, [1, 1, 1], 0, 0);
    let old = 0x8765_4321_0abc_def0u64;
    let value = 0x1122_3344_5566_7788u64;
    let mut e = env();
    e.uniforms.insert((0, ABI_BINDING), 0x10000);
    e.uniforms.insert((0, MEMORY_BINDING), 0x100000);
    for (address, fault, updated) in [
        (4088u32, 0, true),
        (4092, fault::MISALIGNED, false),
        (8192, fault::OUTSIDE, false),
    ] {
        let words = prog(&[
            vec![vop1(1, 1, 255)[0], address],
            vec![vop1(1, 4, 255)[0], value as u32],
            vec![vop1(1, 5, 255)[0], (value >> 32) as u32],
            global(80, 6, 1, 4, 0, 0),
        ]);
        let p = Isa::Ps5.decode_all(&words).unwrap();
        let shader = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&shader);
        let mut mem = Memory {
            regions: vec![(0x10000, vec![0; 512]), (0x100000, vec![0; 8192])],
        };
        mem.write(0x100000 + 4088, 8, old);
        mem.write(0x100000 + 4096, 8, old);
        mem.write(0x100000 + 8184, 8, old);
        let mut out = run_workgroup(
            &shader,
            &e,
            &Memory { regions: vec![] },
            mem,
            [1, 1, 1],
            1,
            1_000_000,
        )
        .unwrap();
        assert_eq!(
            out.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4),
            u64::from(fault)
        );
        assert_eq!(
            out.mem.read(0x100000 + 4088, 8),
            if updated { value } else { old }
        );
        assert_eq!(out.mem.read(0x100000 + 4096, 8), old);
        assert_eq!(out.mem.read(0x100000 + 8184, 8), old);
    }
}
#[test]
fn ps5_global_x2_refuses_unverified_floating_dlc_only() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{Lower, Options},
    };

    let o = Options::compute_wave(2, [1, 1, 1], 0, 0);
    for op in [94, 95, 96] {
        for flags in [0, 1 << 16, 1 << 17, 3 << 16] {
            let mut ins = global(op, 8, 0, 4, 0, 0);
            ins[0] |= flags;
            let p = Isa::Ps5.decode_all(&prog(&[ins.clone()])).unwrap();
            assert!(Isa::Ps5.lower(&p, &o).is_ok());
            ins[0] |= 1 << 12;
            let p = Isa::Ps5.decode_all(&prog(&[ins])).unwrap();
            let error = Isa::Ps5.lower(&p, &o).err().map(|e| e.to_string());
            assert!(
                error
                    .as_deref()
                    .is_some_and(|e| e.contains("unverified floating GLOBAL x2 DLC")),
                "op {op} flags {flags}: {error:?}"
            );
        }
    }
}

#[test]
fn ps5_global_integer_atomics() {
    use relift_gpu_amdgpu::lower::Lower;
    use relift_gpu_amdgpu::{Decode, Isa};
    let mut w = wave_with_memory();
    w.s[EXEC_LO as usize] = 0xf5ffffff;
    w.s[8] = 8;
    w.splat(3, 0);
    for l in 0..32 {
        w.v[2][l] = 4 * l as u32 + 8;
        w.v[4][l] = (l as u32).wrapping_mul(0x9e3779b9);
        w.v[5][l] = w.mem[l] ^ (l as u32 & 1);
    }
    for op in [48, 49, 50, 51, 53, 54, 55, 56, 57, 58, 59] {
        for glc in [0, 1] {
            let base = if glc == 0 { NULL } else { 8 };
            let mut ins = global(op, 5, 2, 4, base, -8 - 8 * glc as i32);
            ins[0] |= glc << 16 | 1 << 17 | 1 << 12;
            let p = Isa::Ps5.decode_all(&prog(&[ins])).unwrap();
            let shader = Isa::Ps5.lower(&p, &options()).unwrap();
            spirv_val(&shader);
            let out = run_module(&relift_gpu_spvi::Module::parse(&shader), &w);
            assert_eq!(out.fault, 0);
            for l in 0..32 {
                let on = w.s[EXEC_LO as usize] >> l & 1 != 0;
                let x = w.v[4][l];
                let old = w.mem[l];
                let new = match op {
                    48 => x,
                    49 if w.v[5][l] != old => old,
                    49 => x,
                    50 => old.wrapping_add(x),
                    51 => old.wrapping_sub(x),
                    53 => (old as i32).min(x as i32) as u32,
                    54 => old.min(x),
                    55 => (old as i32).max(x as i32) as u32,
                    56 => old.max(x),
                    57 => old & x,
                    58 => old | x,
                    _ => old ^ x,
                };
                let result = if on && glc == 1 { old } else { w.v[5][l] };
                assert_eq!(out.v[5][l], result, "op {op} lane {l}");
                assert_eq!(out.mem[l], if on { new } else { old }, "op {op} lane {l}");
            }
        }
    }
}

#[test]
fn ps5_global_atomic_addresses() {
    use relift_gpu_amdgpu::lower::{Lower, Options, lower_ps5_live_v1};
    use relift_gpu_amdgpu::{Decode, Isa};
    let live = Options::compute_wave(8, [1, 1, 1], 0, 0);
    for base in [VCC_LO, 8, NULL, 127, EXEC_LO] {
        for offset in [-2048, 2047] {
            for glc in [0, 1] {
                let mut w = wave_with_memory();
                w.s[EXEC_LO as usize] = 5;
                w.s[127] = 0;
                let b = match base {
                    NULL | 127 => 0,
                    EXEC_LO => 5,
                    _ => {
                        w.s[base as usize] = 16;
                        w.s[base as usize + 1] = 0;
                        16
                    }
                };
                w.splat(3, 0);
                w.splat(4, 7);
                let delta = b + offset;
                w.v[2][0] = (4096 - delta) as u32;
                w.v[2][1] = (4100 - delta) as u32;
                w.v[2][2] = (KAT_MEMORY_BYTES as i32 - delta) as u32;
                let mut ins = global(50, 5, 2, 4, base, offset);
                ins[0] |= glc << 16;
                let p = Isa::Ps5.decode_all(&prog(&[ins])).unwrap();
                let shader = Isa::Ps5.lower(&p, &options()).unwrap();
                spirv_val(&shader);
                let out = run_module(&relift_gpu_spvi::Module::parse(&shader), &w);
                assert_eq!(out.fault, fault::OUTSIDE);
                if glc == 1 {
                    w.v[5][0] = w.mem[1024];
                    w.v[5][2] = 0;
                }
                w.mem[1024] += 7;
                assert_eq!(out.mem, w.mem);
                assert_eq!(out.v[5], w.v[5]);
                spirv_val(&lower_ps5_live_v1(&p, &live).unwrap());
            }
        }
    }
    for ins in [
        global(50, 5, 2, 4, 108, 0),
        global(50, 5, 2, 4, 9, 0),
        global(50, 5, 255, 4, 127, 0),
        global(50, 5, 255, 4, NULL, 0),
        global(49, 5, 2, 255, 8, 0),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[ins])).unwrap();
        assert!(Isa::Ps5.lower(&p, &options()).is_err());
        assert!(lower_ps5_live_v1(&p, &live).is_err());
    }
}

fn byte_at(mem: &[u32], addr: u32) -> u32 {
    mem[(addr / 4) as usize] >> (8 * (addr % 4)) & 0xff
}

/// GLOBAL with a 64-bit VGPR address (SADDR off): dword loads and stores
/// per lane under EXEC, with the signed instruction offset.
#[test]
fn global_vgpr_address() {
    let exec = 0xdfff_fffd;
    let mut w = wave_with_memory();
    w.s[EXEC_LO as usize] = exec;
    for l in 0..32u32 {
        w.v[2][l as usize] = 0x100 + 8 * l;
        w.v[3][l as usize] = 0;
        w.v[4][l as usize] = 0x7700_0000 | l;
    }
    let code = prog(&[
        global(12, 6, 2, 0, NULL, -8),
        global(28, 0, 2, 4, NULL, 0x200),
    ]);
    assert_eq!(
        dis(&code[..2]),
        "global_load_dword v6, v[2:3], off offset:-8"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let on = exec >> l & 1 == 1;
        let a = 0x100 + 8 * l - 8;
        let want = if on {
            w.mem[(a / 4) as usize]
        } else {
            6 << 16 | l
        };
        assert_eq!(w2.v[6][l as usize], want);
        let s = ((0x100 + 8 * l + 0x200) / 4) as usize;
        assert_eq!(w2.mem[s], if on { 0x7700_0000 | l } else { w.mem[s] });
    }
    assert_eq!(w2.fault, 0);
}

/// GLOBAL with an SGPR base and a 32-bit VGPR offset, and the X2, X3 and
/// X4 forms.
#[test]
fn global_saddr_and_wide() {
    let mut w = wave_with_memory();
    w.s[10] = 0x800;
    w.s[11] = 0;
    w.s[12] = 0x1000;
    w.s[13] = 0;
    for l in 0..32u32 {
        w.v[2][l as usize] = 16 * l;
        for c in 0..4u32 {
            w.v[20 + c as usize][l as usize] = 0x5500_0000 | l << 8 | c;
        }
    }
    let code = prog(&[
        global(13, 6, 2, 0, 10, 0),
        global(15, 8, 2, 0, 10, 4),
        global(14, 12, 2, 0, 10, -16),
        global(30, 0, 2, 20, 10, 0x400),
        global(29, 0, 2, 20, 12, 0),
        global(31, 0, 2, 20, 12, 0x200),
    ]);
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let lu = l as usize;
        let word = |a: u32| w.mem[(a / 4) as usize];
        let base = 0x800 + 16 * l;
        assert_eq!([w2.v[6][lu], w2.v[7][lu]], [word(base), word(base + 4)]);
        let three = [word(base + 4), word(base + 8), word(base + 12)];
        assert_eq!([w2.v[8][lu], w2.v[9][lu], w2.v[10][lu]], three);
        for c in 0..4 {
            assert_eq!(w2.v[12 + c as usize][lu], word(base - 16 + 4 * c));
        }
        let data = |c: u32| 0x5500_0000 | l << 8 | c;
        for c in 0..4u32 {
            assert_eq!(w2.mem[((0xc00 + 16 * l + 4 * c) / 4) as usize], data(c));
        }
        let x2 = ((0x1000 + 16 * l) / 4) as usize;
        let x3 = ((0x1200 + 16 * l) / 4) as usize;
        assert_eq!(w2.mem[x2 + 2], w.mem[x2 + 2]);
        assert_eq!(w2.mem[x3 + 3], w.mem[x3 + 3]);
        assert_eq!([w2.mem[x2], w2.mem[x2 + 1]], [data(0), data(1)]);
        assert_eq!(w2.mem[x3..x3 + 3], [data(0), data(1), data(2)]);
    }
}

/// Byte and short loads extend by sign or zero; byte and short stores
/// keep the rest of the word.
#[test]
fn global_bytes_and_shorts() {
    let mut w = wave_with_memory();
    w.mem[0x40] = 0x80ff_7f01;
    w.mem[0x41] = 0x8001_7ffe;
    for l in 0..32u32 {
        w.v[2][l as usize] = 0x100 + (l % 4);
        w.v[3][l as usize] = 0;
        w.v[4][l as usize] = 0x104 + 2 * (l % 2);
        w.v[5][l as usize] = 0;
        w.v[8][l as usize] = 0x200 + l;
        w.v[9][l as usize] = 0;
        w.v[10][l as usize] = 0x300 + 2 * l;
        w.v[11][l as usize] = 0;
        w.v[12][l as usize] = 0xabcd_e000 | l;
    }
    let code = prog(&[
        global(8, 20, 2, 0, NULL, 0),
        global(9, 21, 2, 0, NULL, 0),
        global(10, 22, 4, 0, NULL, 0),
        global(11, 23, 4, 0, NULL, 0),
        global(24, 0, 8, 12, NULL, 0),
        global(26, 0, 10, 12, NULL, 0),
    ]);
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let lu = l as usize;
        let b = byte_at(&w.mem, 0x100 + l % 4);
        assert_eq!(w2.v[20][lu], b);
        assert_eq!(w2.v[21][lu], b as u8 as i8 as i32 as u32);
        let h = w.mem[0x41] >> (16 * (l % 2)) & 0xffff;
        assert_eq!(w2.v[22][lu], h);
        assert_eq!(w2.v[23][lu], h as u16 as i16 as i32 as u32);
        assert_eq!(byte_at(&w2.mem, 0x200 + l), l);
        let s = w2.mem[((0x300 + 2 * l) / 4) as usize] >> (16 * (l % 2)) & 0xffff;
        assert_eq!(s, 0xe000 | l);
    }
    assert_eq!(w2.mem[0x88], w.mem[0x88]);
}

/// An access outside the window or not aligned to its size reads zero,
/// writes nothing and sets a fault bit.
#[test]
fn global_faults() {
    let mut w = wave_with_memory();
    w.s[EXEC_LO as usize] = 0b111;
    w.v[2][0] = 0x10;
    w.v[2][1] = 0x11;
    w.v[2][2] = KAT_MEMORY_BYTES - 4;
    w.v[3] = [0; 32];
    w.v[3][2] = 1;
    let w2 = run(&prog(&[global(12, 6, 2, 0, NULL, 0)]), &w);
    assert_eq!(w2.v[6][0], w.mem[4]);
    assert_eq!(w2.v[6][1], 0);
    assert_eq!(w2.v[6][2], 0);
    assert_eq!(w2.fault, fault::MISALIGNED | fault::OUTSIDE);
    w.v[3][2] = 0;
    w.v[2][1] = 0x20;
    let w2 = run(&prog(&[global(28, 0, 2, 2, NULL, 4)]), &w);
    assert_eq!(w2.fault, fault::OUTSIDE);
    assert_eq!(w2.mem[0x14 / 4], 0x10);
    assert_eq!(w2.mem[0x24 / 4], 0x20);
}

/// A raw buffer resource (stride 0, OOB_SELECT 3): base, SOFFSET,
/// VGPR offset and instruction offset add, and each dword past
/// NUM_RECORDS reads zero and is not written.
fn raw_resource(w: &mut Wave, quad: usize, base: u32, num_records: u32) {
    w.s[4 * quad] = base;
    w.s[4 * quad + 1] = 0;
    w.s[4 * quad + 2] = num_records;
    w.s[4 * quad + 3] = 3 << 28 | 0x0002_7fac;
}

#[test]
fn ps5_atomic_x2_updates_and_returns_a_single_qword() {
    use relift_gpu_amdgpu::{
        Decode, Isa,
        lower::{ABI_BINDING, ABI_FAULT, Lower, MEMORY_BINDING, Options},
    };
    use relift_gpu_spvi::{Memory, group::run_workgroup};
    let o = Options::compute_wave(6, [1, 1, 1], 0, 0);
    let x = 0x55aa55aa01234567u64;
    let old = 0xabcdef0123456789u64;
    for (op, result) in [
        (0xe1400000, x),
        (0xe1640000, old & x),
        (0xe1680000, old | x),
    ] {
        for (glc, offset, limit) in [(true, 0, 8), (false, 0, 8), (true, 0, 7), (true, 4, 16)] {
            let w = prog(&[
                vop1(1, 2, 4),
                vop1(1, 3, 5),
                vec![op | offset | (u32::from(glc) << 14), 0x80000200],
                global(28, 0, 0, 2, 0, 8),
                global(28, 0, 0, 3, 0, 12),
            ]);
            let p = Isa::Ps5.decode_all(&w).unwrap();
            let spv = Isa::Ps5.lower(&p, &o).unwrap();
            spirv_val(&spv);
            assert!(spv.windows(2).any(|w| w == [0x20011, 12]));
            let mut words = &spv[5..];
            let mut bound = std::collections::BTreeSet::new();
            let mut aliases = std::collections::BTreeSet::new();
            while !words.is_empty() {
                let (inst, rest) = words.split_at((words[0] >> 16) as usize);
                match inst {
                    [0x40047, id, 33, MEMORY_BINDING] => {
                        bound.insert(*id);
                    }
                    [0x30047, id, 20] => {
                        aliases.insert(*id);
                    }
                    _ => {}
                }
                words = rest;
            }
            assert_eq!(bound.len(), 2);
            assert_eq!(aliases, bound);
            let mut env = env();
            env.uniforms.insert((0, ABI_BINDING), 0x10000);
            env.uniforms.insert((0, MEMORY_BINDING), 0x100000);
            let mut mem = Memory {
                regions: vec![(0x10000, vec![0; 512]), (0x100000, vec![0; 16])],
            };
            mem.write(0x10008, 4, limit);
            mem.write(0x1000c, 4, 0x30027fac);
            mem.write(0x10010, 8, x);
            mem.write(0x100000, 8, old);
            let mut done = run_workgroup(
                &spv,
                &env,
                &Memory { regions: vec![] },
                mem,
                [1, 1, 1],
                1,
                1000000,
            )
            .unwrap();
            let valid = limit == 8;
            assert_eq!(done.mem.read(0x100000, 8), if valid { result } else { old });
            assert_eq!(
                done.mem.read(0x100008, 8),
                if !glc {
                    x
                } else if valid {
                    old
                } else {
                    0
                }
            );
            assert_eq!(
                done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4),
                u64::from(offset != 0)
            );
        }
    }
    let p = Isa::Ps5
        .decode_all(&[0xe1680000, 0x8000ff00, 0xbf810000])
        .unwrap();
    assert!(Isa::Ps5.lower(&p, &o).is_err());
}

#[test]
fn float_atomics_follow_input_mode_but_return_raw_memory() {
    use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
    let mut w = wave_with_memory();
    raw_resource(&mut w, 1, 0x400, 128);
    w.s[EXEC_LO as usize] = 255;
    let cases = [
        (0, 0x80000000, 0x80000000, 0),
        (1, 0x80000001, 0x80000000, 0),
        (0x7fc00123, 0x3f800000, 0x3f800000, 0x3f800000),
        (0xff800003, 0x7fc00123, 0xffc00003, 0xffc00003),
        (0x7f800012, 0xff800003, 0xffc00003, 0xffc00003),
        (0x7fc00033, 0xffc00044, 0xffc00044, 0xffc00044),
        (0xbf800000, 0x7f800000, 0xbf800000, 0x7f800000),
        (0xff800000, 0x80800000, 0xff800000, 0x80800000),
    ];
    for (l, &(old, x, _, _)) in cases.iter().enumerate() {
        w.mem[256 + l] = old;
        w.v[2][l] = 4 * l as u32;
        w.v[6][l] = x;
    }
    for mode in [0xc0, 0xd0, 0xe0, 0xf0] {
        let mut o = options();
        o.float_mode = mode;
        for op in [63, 64] {
            for glc in [true, false] {
                let mut code = mubuf(op, 6, 2, 1, int(0), 0);
                code[0] |= u32::from(glc) << 14;
                let p = Isa::Ps5.decode_all(&prog(&[code])).unwrap();
                let spv = Isa::Ps5.lower(&p, &o).unwrap();
                spirv_val(&spv);
                let out = run_module(&relift_gpu_spvi::Module::parse(&spv), &w);
                for (l, &(old, x, min, max)) in cases.iter().enumerate() {
                    let (min, max) = if old == 1 && mode & 0x10 != 0 {
                        (x, old)
                    } else {
                        (min, max)
                    };
                    assert_eq!(
                        out.mem[256 + l],
                        if op == 63 { min } else { max },
                        "mode {mode:x}"
                    );
                    assert_eq!(out.v[6][l], if glc { old } else { x });
                }
                assert_eq!(out.fault, 0);
            }
        }
    }
}

#[test]
fn buffer_atomics_return_previous_value_only_with_glc() {
    let mut w = wave_with_memory();
    raw_resource(&mut w, 1, 0x400, 4);
    w.s[EXEC_LO as usize] = 1;
    w.splat(6, 7);
    w.splat(7, 0xfffffffe);
    w.splat(2, 0);
    w.mem[256] = 0xfffffffe;
    for (op, expected) in [
        (48, 7),
        (49, 7),
        (50, 5),
        (51, 0xfffffff7),
        (53, 0xfffffffe),
        (54, 7),
        (55, 7),
        (56, 0xfffffffe),
        (57, 6),
        (58, 0xffffffff),
        (59, 0xfffffff9),
    ] {
        for glc in [false, true] {
            let mut code = mubuf(op, 6, 2, 1, int(0), 0);
            code[0] |= u32::from(glc) << 14;
            let out = run(&prog(&[code]), &w);
            assert_eq!(out.mem[256], expected);
            assert_eq!(out.v[6][0], if glc { 0xfffffffe } else { 7 });
            assert_eq!(out.v[6][1], 7);
            assert_eq!(out.fault, 0);
        }
    }
    w.splat(7, 0);
    let out = run(&prog(&[mubuf(49, 6, 2, 1, int(0), 0)]), &w);
    assert_eq!(out.mem, w.mem);
    w.s[EXEC_LO as usize] = u32::MAX;
    let out = run(&prog(&[mubuf(50, 6, 2, 1, int(0), 0)]), &w);
    assert_eq!(out.mem[256], 222);
    w.splat(2, 4);
    let mut code = mubuf(50, 6, 2, 1, int(0), 0);
    code[0] |= 1 << 14;
    let out = run(&prog(&[code]), &w);
    assert_eq!(out.mem, w.mem);
    assert_eq!(out.v[6], [0; 32]);
    assert_eq!(out.fault, 0);
}

#[test]
fn buffer_raw_offsets_and_range() {
    let mut w = wave_with_memory();
    raw_resource(&mut w, 1, 0x400, 0x48);
    w.s[9] = 8;
    for l in 0..32u32 {
        w.v[2][l as usize] = 4 * l;
        w.v[3][l as usize] = 0x6600_0000 | l;
    }
    let code = prog(&[
        mubuf(12, 6, 2, 1, 9, 4),
        mubuf(14, 10, 2, 1, int(0), 0),
        mubuf(28, 3, 2, 1, int(4), 0x20),
    ]);
    assert_eq!(
        dis(&code[..2]),
        "buffer_load_dword v6, v2, s[4:7], s9 offen offset:4"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let lu = l as usize;
        let rel = 8 + 4 * l + 4;
        let want = if rel + 4 <= 0x48 {
            w.mem[((0x400 + rel) / 4) as usize]
        } else {
            0
        };
        assert_eq!(w2.v[6][lu], want, "lane {l}");
        for c in 0..4u32 {
            let rel = 4 * l + 4 * c;
            let want = if rel + 4 <= 0x48 {
                w.mem[((0x400 + rel) / 4) as usize]
            } else {
                0
            };
            assert_eq!(w2.v[10 + c as usize][lu], want, "x4 lane {l} c {c}");
        }
        let rel = 4 + 4 * l + 0x20;
        let at = ((0x400 + rel) / 4) as usize;
        let want = if rel + 4 <= 0x48 {
            0x6600_0000 | l
        } else {
            w.mem[at]
        };
        if at < w.mem.len() {
            assert_eq!(w2.mem[at], want, "store lane {l}");
        }
    }
    assert_eq!(w2.fault, 0);
}

/// IDXEN with a stride: the index VGPR times the stride plus the offset
/// VGPR; a resource the form does not model reads zero and sets a fault.
#[test]
fn buffer_index_and_unmodelled_resources() {
    let mut w = wave_with_memory();
    raw_resource(&mut w, 2, 0x800, 0x1000);
    w.s[9] = 12 << 16;
    for l in 0..32u32 {
        w.v[2][l as usize] = l;
        w.v[3][l as usize] = 4 * (l % 3);
    }
    let code = prog(&[[
        0xe000_0000 | 12 << 18 | 1 << 13 | 1 << 12,
        2 | 6 << 8 | 2 << 16 | 0x80 << 24,
    ]
    .to_vec()]);
    assert_eq!(
        dis(&code),
        "buffer_load_dword v6, v[2:3], s[8:11], 0 idxen offen"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let a = 0x800 + 12 * l + 4 * (l % 3);
        assert_eq!(w2.v[6][l as usize], w.mem[(a / 4) as usize]);
    }
    for word3 in [0x0002_7fac, 1 << 28 | 0x0002_7fac, 3 << 28 | 1 << 23] {
        let mut w3 = w.clone();
        w3.s[11] = word3;
        let w4 = run(&code, &w3);
        assert_eq!(w4.v[6], [0; 32]);
        assert_eq!(w4.fault, fault::RESOURCE);
    }
}

#[test]
fn runtime_wave_rejects_unsupported_modes_and_shared_state() {
    let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(2, [51, 1, 1], 5, 0);
    o.float_mode = 0;
    for (words, why) in [
        (vopc(136, v(2), 7), "denormals"),
        ([sopp(5, 1), sopp(10, 0)].concat(), "S_BARRIER"),
        (vec![0xd8d80000, 0x01000000], "DS_READ_B32"),
        (vec![0xdc304000, 0x017d0000], "SCRATCH_LOAD_DWORD"),
        (vec![0x64140f02], "V_ADD_F16"),
        (vec![0xd5640000, 0x02020902], "V_ADD_F64"),
    ] {
        let err = lower_with(&prog(&[words]), &o).expect_err(why);
        assert!(err.to_string().contains(why), "{err}");
    }
    assert!(lower_with(&sopp(12, 0), &o).is_err());
    assert!(lower_with(&prog(&[sopp(2, 1)]), &o).is_err());
}

#[test]
fn runtime_wave_reports_unresolved_register_jumps() {
    let o = relift_gpu_amdgpu::lower::Options::compute_wave(10, [32, 1, 1], 0, 0);
    for (op, name) in [(32, "S_SETPC_B64"), (33, "S_SWAPPC_B64")] {
        let jump = sop1(op, if op == 32 { 0 } else { 16 }, 8);
        for p in [jump.clone(), [jump.clone(), sopp(1, 0)].concat()] {
            let err = lower_with(&p, &o).unwrap_err().to_string();
            assert!(
                err.contains(name) && err.contains("unresolved register jump"),
                "{err}"
            );
        }
        spirv_val(&lower_with(&[sopp(2, 1), jump, sopp(1, 0)].concat(), &o).unwrap());
    }
}

#[test]
fn runtime_wave_checks_only_reachable_exits() {
    let o = relift_gpu_amdgpu::lower::Options::compute_wave(0, [1, 1, 1], 0, 0);
    let code = [sopp(2, 1), sopp(1, 0), sopp(2, -2)].concat();
    spirv_val(&lower_with(&code, &o).unwrap());
    let dead = [sopp(1, 0), sopp(2, 0)].concat();
    spirv_val(&lower_with(&dead, &o).unwrap());
    for bad in [
        vec![],
        [sopp(2, 1), sopp(1, 0), sopp(5, -2)].concat(),
        sopp(2, 0),
        sopp(12, 0),
    ] {
        assert!(lower_with(&bad, &o).is_err());
    }
}

#[test]
fn runtime_wave_ids_and_tail_mask() {
    let code = prog(&[
        vop2(26, 3, int(2), 0),
        vop2(37, 4, 2, 0),
        sop1(3, 5, int(2)),
        vop2(37, 4, 3, 4),
        sop2(1, 5, 5, int(1)),
        sopc(1, 5, int(0)),
        sopp(5, -4),
        global(28, 0, 3, 4, 0, 0),
        sopp(12, 0),
    ]);
    let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(2, [51, 1, 1], 5, 0);
    o.float_mode = 0;
    let inv = Invocation {
        abi: [0; relift_gpu_amdgpu::lower::ABI_WORDS as usize],
        mem: vec![u32::MAX; 64],
        inputs: vec![],
        outputs: vec![],
    };
    for wave in 0..2 {
        let r = run_invocation(&code, &o, &inv, [5, 7, 11], wave);
        assert_eq!(r.abi[relift_gpu_amdgpu::lower::ABI_FAULT as usize], 0);
        for (id, word) in (0..64).zip(r.mem) {
            let active = id / 32 == wave && id < 51;
            assert_eq!(word, if active { id + 5 + 2 * 11 } else { u32::MAX });
        }
    }
    let float = prog(&[vop2(3, 1, v(0), 0)]);
    assert!(
        lower_with(&float, &o)
            .unwrap_err()
            .to_string()
            .contains("denormals")
    );
}

/// A small kernel: each lane loads two dwords, adds them, and stores the
/// sum, skipping the work with S_CBRANCH_EXECZ when no lane is on.
#[test]
fn kernel_add_arrays() {
    for exec in [u32::MAX, 0x0000_ffff, 0] {
        let mut w = wave_with_memory();
        w.s[EXEC_LO as usize] = exec;
        w.s[0] = 0x1000;
        w.s[1] = 0;
        w.s[2] = 0x2000;
        w.s[3] = 0;
        for l in 0..32u32 {
            w.v[0][l as usize] = l;
        }
        let code = prog(&[
            sopp(8, 8),
            vop2(26, 1, int(2), 0),
            global(12, 2, 1, 0, 0, 0),
            global(12, 3, 1, 0, 2, 0),
            vop2(37, 4, v(2), 3),
            global(28, 0, 1, 4, 2, 0x80),
            sopp(12, 0),
            sop1(3, 20, int(7)),
        ]);
        let w2 = run(&code, &w);
        for l in 0..32u32 {
            let a = w.mem[(0x1000 / 4 + l) as usize];
            let b = w.mem[(0x2000 / 4 + l) as usize];
            let at = (0x2080 / 4 + l) as usize;
            let want = if exec >> l & 1 == 1 {
                a.wrapping_add(b)
            } else {
                w.mem[at]
            };
            assert_eq!(w2.mem[at], want);
        }
        assert_eq!(w2.s[20], 7);
    }
}
