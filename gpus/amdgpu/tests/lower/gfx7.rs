//! llvm-mc 23.1.1 -triple=amdgcn -mcpu=bonaire -show-encoding.

mod lane;
mod predicates;
mod wave;

use super::common::spirv_val;
use relift_gpu_amdgpu::gfx7::lower;

#[test]
fn gfx7_relative_scalar() {
    let emit = |body: &[u32]| {
        let mut code = vec![0xbe800381, 0xbe810382, 0xbe820383, 0xbe830384];
        code.extend(body);
        code.extend([0x7e000200, 0xf800180f, 0, 0xbf810000]);
        lower(&code, true)
    };
    for opcode in 0x2e..=0x31 {
        let word = 0xbe800000 | (opcode << 8);
        spirv_val(&emit(&[0xbefc0382, word]).unwrap());
        assert!(emit(&[word]).is_err());
        if opcode & 1 != 0 {
            assert!(emit(&[0xbefc0381, word]).is_err());
            assert!(emit(&[0xbefc0382, word | 1]).is_err());
            assert!(emit(&[0xbefc0382, word | 0x10000]).is_err());
        }
    }
}

#[test]
fn gfx7_relative_vector() {
    let emit = |body: &[u32], pixel| {
        let mut code = Vec::new();
        for dst in 0..8 {
            code.push(0x7e000280 | (dst << 17));
        }
        code.extend(body);
        code.extend([
            if pixel { 0xf800180f } else { 0xf80008cf },
            0x03020100,
            0xbf810000,
        ]);
        lower(&code, pixel)
    };
    for opcode in 0x42..=0x44 {
        let short = 0x7e000101 | (opcode << 9);
        let long = 0xd0000000 | ((opcode + 0x180) << 17);
        for pixel in [false, true] {
            spirv_val(&emit(&[0xbefc03ff, u32::MAX, short], pixel).unwrap());
            spirv_val(&emit(&[0xbefc0381, long, 0x101], pixel).unwrap());
        }
        assert!(emit(&[short], true).is_err());
        for bit in 8..17 {
            assert!(emit(&[0xbefc0381, long | (1 << bit), 0x101], true).is_err());
        }
        for bit in 9..32 {
            assert!(emit(&[0xbefc0381, long, 0x101 | (1 << bit)], true).is_err());
        }
        if opcode != 0x42 {
            assert!(emit(&[0xbefc0381, long, 128], true).is_err());
        }
    }
}

#[test]
fn gfx7_ternary_modifiers() {
    for opcode in [0x144, 0x145, 0x146, 0x147, 0x150] {
        let emit = |flags: u32, args| {
            let mut code = PS[..2].to_vec();
            code.extend([0xd0000001 | (opcode << 17) | flags, args]);
            code.extend([0xf800180f, 0x01010101, 0xbf810000]);
            lower(&code, true)
        };
        let src = 0x101 | (0x101 << 9) | (0x101 << 18);
        spirv_val(&emit(0, src).unwrap());
        for flags in 0..16 {
            for mods in 0..32 {
                assert!(emit(flags << 8, src | (mods << 27)).is_ok());
            }
        }
        for bit in 12..17 {
            assert!(emit(1 << bit, src).is_err());
        }
        for shift in [0, 9, 18] {
            assert!(emit(0, (src & !(511 << shift)) | (255 << shift)).is_err());
        }
    }
}

/// AMD Sea Islands chapter 13, VOP1/VOP2 and VOP3a. Unary and binary
/// instructions reject unused sources. Integer inputs have no ABS or NEG.
#[test]
fn gfx7_single_arithmetic() {
    for opcode in [
        0x103, 0x104, 0x105, 0x108, 0x10d, 0x10e, 0x10f, 0x110, 0x185, 0x186, 0x1a0, 0x1a1, 0x1a2,
        0x1a3, 0x1a4,
    ] {
        let unary = opcode >= 0x180;
        let int = matches!(opcode, 0x185 | 0x186);
        let short = if unary {
            0x7e020101 | ((opcode - 0x180) << 9)
        } else {
            ((opcode - 0x100) << 25) | 0x20301
        };
        let long = 0xd0000001 | (opcode << 17);
        let args = if unary { 0x101 } else { 0x20301 };
        let emit = |words: &[u32]| {
            let mut code = PS[..2].to_vec();
            code.extend(words);
            code.extend([0xf800180f, 0x01010101, 0xbf810000]);
            lower(&code, true)
        };
        let expected = emit(&[short]).unwrap();
        spirv_val(&expected);
        assert_eq!(emit(&[long, args]).unwrap(), expected);
        spirv_val(&emit(&[(short & !511) | 255, 0x80000001]).unwrap());
        let mods = if int {
            1
        } else if unary {
            2
        } else {
            4
        };
        for a in 0..mods {
            for n in 0..mods {
                for scale in 0..8 {
                    let spv = emit(&[
                        long | (a << 8) | ((scale >> 2) << 11),
                        args | (n << 29) | ((scale & 3) << 27),
                    ])
                    .unwrap();
                    assert!(!spv.is_empty());
                }
            }
        }
        for bit in 8..17 {
            if bit != 11 && bit >= 8 + mods.trailing_zeros() {
                assert!(emit(&[long | (1 << bit), args]).is_err());
            }
        }
        for bit in (if unary { 9 } else { 18 })..27 {
            assert!(emit(&[long, args | (1 << bit)]).is_err());
        }
        for bit in (29 + mods.trailing_zeros())..32 {
            assert!(emit(&[long, args | (1 << bit)]).is_err());
        }
        assert!(emit(&[long, (args & !511) | 255]).is_err());
    }
}

/// Sea Islands 12.2 and 13: integer VOPC and VOP3a have no FP modifiers.
#[test]
fn gfx7_integer_compare_forms() {
    for base in [0x80, 0xa0, 0xc0, 0xe0] {
        for opcode in base..base + 8 {
            let short = 0x7c000000 | (opcode << 17) | 0x200;
            let long = 0xd000006a | (opcode << 17);
            let args = 0x101 | (0x101 << 9);
            let emit = |words: &[u32]| {
                let mut code = PS[..2].to_vec();
                code.extend(words);
                code.extend([0x00020280, 0xf800180f, 0x01020201, 0xbf810000]);
                lower(&code, true)
            };
            let expected = emit(&[short | 0x101]).unwrap();
            spirv_val(&expected);
            assert_eq!(emit(&[long, args]).unwrap(), expected);
            spirv_val(&emit(&[short | 255, 0x80000000]).unwrap());
            for bit in 8..17 {
                assert!(emit(&[long | (1 << bit), args]).is_err());
            }
            for bit in 18..32 {
                assert!(emit(&[long, args | (1 << bit)]).is_err());
            }
            assert!(emit(&[long | 1, args]).is_err());
            assert!(emit(&[long, args | 0x1ff]).is_err());
            assert!(emit(&[long | (16 << 17), args]).is_err());
        }
    }
}

/// Sea Islands 6.2: integer ops lack FP modifiers. VOP2 accepts a trailing
/// literal; VOP3a input selectors cannot name one.
#[test]
fn gfx7_valu_integer_forms() {
    for opcode in (0x111..=0x11a).chain([
        0x10a, 0x10c, 0x130, 0x131, 0x142, 0x143, 0x148, 0x149, 0x14a, 0x14d, 0x14e, 0x15a, 0x15b,
        0x15c, 0x15d, 0x16a, 0x16c, 0x11e, 0x122, 0x152, 0x153, 0x155, 0x156, 0x158, 0x159, 0x169,
        0x16b,
    ]) {
        let ternary = (0x142..=0x15d).contains(&opcode);
        let wide = 0xd0000003 | (opcode << 17);
        let rhs = (0x101 << 9) | if ternary { 0x102 << 18 } else { 0 };
        let shader = |instruction: &[u32]| {
            let mut code = vec![0xbe8003ff, 0xbf810000, 0x7e0202f2, 0x7e040280];
            code.extend(instruction);
            code.extend([0xf800180f, 0x03030303, 0xbf810000]);
            assert_eq!(
                relift_gpu_amdgpu::gfx7::program_words(&code),
                Some(code.len())
            );
            lower(&code, true)
        };
        for src in [0, 128, 192, 193, 208, 240, 247, 257] {
            let result = shader(&[wide, rhs | src]).unwrap();
            spirv_val(&result);
            if opcode < 0x140 {
                let short = ((opcode - 0x100) << 25) | 0x60200;
                assert_eq!(shader(&[short | src]).unwrap(), result);
                if src == 0 {
                    assert_eq!(shader(&[short | 255, 0xbf810000]).unwrap(), result);
                }
            }
        }
        assert!(shader(&[wide, rhs | 255]).is_err());
        for bit in 8..17 {
            assert!(shader(&[wide | (1 << bit), rhs]).is_err());
        }
        for bit in (if ternary { 27 } else { 18 })..32 {
            assert!(shader(&[wide, rhs | (1 << bit)]).is_err());
        }
    }
}

#[test]
fn gfx7_relative_moves() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::gfx7::{compute_module, compute_wave_with_registers};
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options, fault};
    let compute_wave = |code: &[u32]| compute_wave_with_registers(code, 104, 256);
    let without_allocation = [0xbefc0306, 0x7e020204, 0x7e088501, 0xbf810000];
    assert!(
        compute_module(&without_allocation)
            .unwrap_err()
            .contains("M0-relative move requires CI register allocation")
    );
    assert!(compute_wave_with_registers(&without_allocation, 6, 8).is_err());
    assert!(compute_wave_with_registers(&without_allocation, 16, 257).is_err());
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    let mut abi = [0; ABI_WORDS as usize];
    abi[..7].copy_from_slice(&[0x10000, 16 << 16, 64, 0x77fac, 0x12345678, 0x9abcdef0, 2]);
    abi[ABI_MEMORY_BASE as usize] = 0x10000;
    let mut inv = Invocation {
        abi,
        mem: vec![0; 256],
        inputs: vec![],
        outputs: vec![],
    };
    let run = |mut words: Vec<u32>, inv: &Invocation| {
        words.extend([0xe0782000, 0x80000400, 0xbf8c0000, 0xbf810000]);
        let spv = compute_wave_with_registers(&words, 16, 8).unwrap();
        spirv_val(&spv);
        let ran = wave::run(&spv, &opts, inv);
        assert_eq!(ran.abi[ABI_FAULT as usize], 0);
        ran.mem
    };
    for index in [2u32, 0] {
        inv.abi[6] = index;
        for code in 0x2eu32..=0x31 {
            let read = code < 0x30;
            let wide = code & 1 != 0;
            let mut words = vec![
                0xbefc0306,
                0xbf820001,
                0xbefc0384,
                0xbe880400,
                0xbe8a0400,
                0xbe880000 | (code << 8) | if read { 2 } else { 4 },
            ];
            words.extend([0x7e080208, 0x7e0a0209, 0x7e0c020a, 0x7e0e020b]);
            let mut expected = [abi[0], abi[1], abi[0], abi[1]];
            let n = if wide { 2 } else { 1 };
            if read {
                let from = match index {
                    0 => 2,
                    2 => 4,
                    _ => 0,
                };
                expected[..n].copy_from_slice(&abi[from..from + n]);
            } else if index <= 2 {
                let at = index as usize;
                expected[at..at + n].copy_from_slice(&abi[4..4 + n]);
            }
            assert_eq!(run(words, &inv), expected.repeat(64), "{code:x} {index}");
        }
        for long in [false, true] {
            for code in 0x42u32..=0x44 {
                let mut words = vec![
                    0x807c8006, 0x7e020204, 0x7e060205, 0x7e080200, 0x7e0a0201, 0x7e0c0202,
                    0x7e0e0203,
                ];
                if long {
                    words.extend([0xd0000004 | (code << 17) | (0x180 << 17), 0x101]);
                } else {
                    words.push(0x7e080101 | (code << 9));
                }
                let mem = run(words, &inv);
                for &chunk in mem.as_chunks::<4>().0 {
                    let mut expected: [u32; 4] = abi[..4].try_into().unwrap();
                    let src = if code == 0x42 {
                        abi[4]
                    } else {
                        match index {
                            0 => abi[4],
                            2 => abi[5],
                            _ => unreachable!(),
                        }
                    };
                    if code == 0x43 {
                        expected[0] = src;
                    } else if index <= 2 {
                        expected[index as usize] = src;
                    }
                    assert_eq!(chunk, expected, "{code:x} {index} {long}");
                }
            }
        }
    }
    for (op, index, bit) in [
        (0xbe883004, 8, fault::SGPR_INDEX),
        (0x7e088501, 4, fault::VGPR),
        (0xbe883104, 1, fault::SGPR_INDEX),
    ] {
        let code = [0xbefc0306, 0x7e020204, op, 0xbf810000];
        let spv = compute_wave_with_registers(&code, 16, 8).unwrap();
        inv.abi[6] = index;
        let ran = wave::run(&spv, &opts, &inv);
        assert_eq!(ran.abi[ABI_FAULT as usize], bit);
        assert_eq!(ran.mem, inv.mem);
    }
    for (op, bit) in [
        (0xbe882e02, fault::SGPR_INDEX),
        (0xbe883004, fault::SGPR_INDEX),
        (0x7e088701, fault::VGPR),
        (0x7e088501, fault::VGPR),
        (0x7e088901, fault::VGPR),
    ] {
        let code = [0xbefc0306, 0x7e020204, op, 0xbf810000];
        let spv = compute_wave(&code).unwrap();
        inv.abi[6] = u32::MAX;
        let ran = wave::run(&spv, &opts, &inv);
        assert_eq!(ran.abi[ABI_FAULT as usize], bit);
        assert_eq!(ran.mem, inv.mem);
    }
    for words in [
        &[0xbe882e02, 0xbf810000][..],
        &[0xbefc0306, 0xd3840104, 0x101, 0xbf810000],
        &[0xbefc0306, 0xbe892f02, 0xbf810000],
    ] {
        assert!(compute_wave(words).is_err());
    }
}

/// Sea Islands §§3, 6, 8: CMPX writes both the destination and EXEC.
/// Restore EXEC after saving it, then publish both pairs to every lane.
/// Sea Islands 7.1–7.2: SBASE s[4:5] holds a byte address. IMM counts
/// dwords; the register and trailing literal give byte offsets.
#[test]
fn gfx7_smem_forms() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    let mut abi = [0; ABI_WORDS as usize];
    abi[..7].copy_from_slice(&[0x10000, 16 << 16, 64, 0x77fac, 0x10400, 0, 11]);
    abi[ABI_MEMORY_BASE as usize] = 0x10000;
    let inv = Invocation {
        abi,
        mem: (0..320).collect(),
        inputs: vec![],
        outputs: vec![],
    };
    for op in 0u32..=4 {
        let count = 1 << op;
        for offset in [0x102, 6, 255] {
            let mut words = vec![0xc0040400u32 | (op << 22) | offset];
            if offset == 255 {
                words.push(9);
            }
            words.push(0xbf8c0000);
            for i in 0..4 {
                words.push(0x7e080200 | (i << 17) | (8 + i * (count - 1) / 3));
            }
            words.extend([0xe0782000, 0x80000400, 0xbf8c0000, 0xbf810000]);
            let spv = relift_gpu_amdgpu::gfx7::compute_wave(&words).unwrap();
            spirv_val(&spv);
            let ran = wave::run(&spv, &opts, &inv);
            assert_eq!(ran.abi[ABI_FAULT as usize], 0);
            let expected = [0, 1, 2, 3].map(|i| 258 + i * (count - 1) / 3);
            for &chunk in ran.mem[..256].as_chunks::<4>().0 {
                assert_eq!(chunk, expected);
            }
            assert_eq!(&ran.mem[256..], &inv.mem[256..]);
        }
    }
}

/// Sea Islands 8.1 and ch. 13. Distinct addresses per lane, both GLC
/// settings, both widths and both successful and failed compare-swaps.
#[test]
fn gfx7_buffer_rmw() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    let mut abi = [0; ABI_WORDS as usize];
    abi[..7].copy_from_slice(&[0x10000, 16 << 16, 64, 0x77fac, 0x10400, 0, 0]);
    abi[ABI_MEMORY_BASE as usize] = 0x10000;
    let mut mem = vec![0xdeadbeef; 768];
    mem[256..264].copy_from_slice(&[0x10800, 16 << 16, 63, 0x77fac, 3, 0, u32::MAX, u32::MAX]);
    for i in 0..64 {
        let old = [u64::MAX, 0, 1, 3, 4, 0xffffffff, 0x8000000000000000][i % 7];
        mem[512 + 4 * i] = old as u32;
        mem[513 + 4 * i] = (old >> 32) as u32;
    }
    let inv = Invocation {
        abi,
        mem,
        inputs: vec![],
        outputs: vec![],
    };
    for wide in [false, true] {
        for op in (0..=13).filter(|&op| op != 4) {
            for glc in [false, true] {
                let opcode = (if wide { 0x50u32 } else { 0x30 }) + op;
                let words = [
                    0xc0c40500,
                    0xbf8c0000,
                    0x7e08020c,
                    if wide { 0x7e0a020d } else { 0x7e0a020e },
                    0x7e0c020e,
                    0x7e0e020f,
                    0xe0002000 | (opcode << 18) | (u32::from(glc) << 14),
                    0x80020400,
                    0xbf8c0000,
                    0xe0782000,
                    0x80000400,
                    0xbf8c0000,
                    0xbf810000,
                ];
                let spv = relift_gpu_amdgpu::gfx7::compute_wave(&words).unwrap();
                spirv_val(&spv);
                let ran = wave::run(&spv, &opts, &inv);
                assert_eq!(ran.abi[ABI_FAULT as usize], 0);
                let mut expected = inv.mem.clone();
                for i in 0..64 {
                    let p = 512 + 4 * i;
                    let mask = if wide { u64::MAX } else { u64::from(u32::MAX) };
                    let x = (u64::from(inv.mem[p]) | (u64::from(inv.mem[p + 1]) << 32)) & mask;
                    let signed = if wide { x as i64 } else { i64::from(x as i32) };
                    let result = match op {
                        0 => 3,
                        1 if x == mask => 3,
                        1 => x,
                        2 => x.wrapping_add(3),
                        3 => x.wrapping_sub(3),
                        5 => signed.min(3) as u64,
                        6 => x.min(3),
                        7 => signed.max(3) as u64,
                        8 => x.max(3),
                        9 => x & 3,
                        10 => x | 3,
                        11 => x ^ 3,
                        12 if x >= 3 => 0,
                        12 => x + 1,
                        13 if x == 0 || x > 3 => 3,
                        13 => x - 1,
                        _ => unreachable!(),
                    };
                    if i < 63 {
                        expected[p] = result as u32;
                        if wide {
                            expected[p + 1] = (result >> 32) as u32;
                        }
                    }
                    let ret = if !glc {
                        3
                    } else if i < 63 {
                        x
                    } else {
                        0
                    };
                    expected[4 * i..4 * i + 4].copy_from_slice(&[
                        ret as u32,
                        if wide { (ret >> 32) as u32 } else { u32::MAX },
                        u32::MAX,
                        u32::MAX,
                    ]);
                }
                assert_eq!(ran.mem, expected, "opcode {opcode:x} glc {glc}");
            }
        }
    }
}

#[test]
fn gfx7_compute_memory_boundaries() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::gfx7::compute_wave;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options, fault};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    let mut abi = [0; ABI_WORDS as usize];
    abi[..7].copy_from_slice(&[0x10000, 0, 16, 0, 1, 0, 0]);
    abi[ABI_MEMORY_BASE as usize] = 0x10000;
    let mut inv = Invocation {
        abi,
        mem: vec![0; 256],
        inputs: vec![],
        outputs: vec![],
    };
    let run = |inv: &Invocation, flag: u32, args: u32| {
        let words = [
            0x7e020204,
            0x7e040205,
            0xe0c80000 | flag,
            args,
            0xbf8c0000,
            0xbf810000,
        ];
        let spv = compute_wave(&words).unwrap();
        spirv_val(&spv);
        wave::run(&spv, &opts, inv)
    };
    for (flags, args, slot) in [
        (4, 0x88000100, Some(3)),
        (8, 0x88000100, None),
        (0, 0x80000100, Some(0)),
    ] {
        let ran = run(&inv, flags, args);
        let mut expected = inv.mem.clone();
        if let Some(i) = slot {
            expected[i] = 64;
        }
        assert_eq!(ran.mem, expected);
        assert_eq!(ran.abi[ABI_FAULT as usize], 0);
    }
    inv.abi[1] = 0x80100000;
    inv.abi[2] = 64;
    inv.abi[3] = 1 << 19;
    let ran = run(&inv, 0x2004, 0x80000100);
    let mut expected = inv.mem.clone();
    for i in 0..64 {
        expected[(i / 8) * 32 + 8 + i % 8] = 1;
    }
    assert_eq!(ran.mem, expected);
    assert_eq!(ran.abi[ABI_FAULT as usize], 0);
    inv.abi[3] = 1 << 23;
    let ran = run(&inv, 0x8000, 0x80000101);
    assert_eq!(ran.mem, inv.mem);
    assert_eq!(ran.abi[ABI_FAULT as usize], fault::RESOURCE);
    let mut addr64 = Invocation {
        abi: inv.abi,
        mem: inv.mem.clone(),
        inputs: vec![],
        outputs: vec![],
    };
    addr64.abi[..6].copy_from_slice(&[0x100, 0, 0, 0, 0x10008, 0]);
    let ran = run(&addr64, 0x8000, 0x80000101);
    assert_eq!(ran.abi[ABI_FAULT as usize], 0);
    assert_eq!(ran.mem[2], 0);
    assert_eq!(ran.mem[66], 64 * 0x10008);
    inv.abi[0] = 0x10400;
    inv.abi[1] = 0;
    inv.abi[3] = 0;
    let ran = run(&inv, 0, 0x80000100);
    assert_eq!(ran.mem, inv.mem);
    assert_eq!(ran.abi[ABI_FAULT as usize], fault::OUTSIDE);
    for word in [
        0xc00404ff,
        0xc0448500,
        0xc0840500 | (2 << 15),
        0xc0040800,
        0xc0040480,
    ] {
        assert!(compute_wave(&[word, 0xbf810000]).is_err(), "{word:x}");
    }
    for (word, args) in [
        (0xe0c8a000, 0x80000000),
        (0xe0c90000, 0x80000000),
        (0xe0c80000, 0x80200000),
        (0xe0c80000, 0x80010000),
        (0xe0c80000, 0x8000ff00),
        (0xe0c80000, 0x07000000),
    ] {
        assert!(
            compute_wave(&[word, args, 0xbf810000]).is_err(),
            "{word:x} {args:x}"
        );
    }
}

#[test]
fn gfx7_rsrc1_contract() {
    let gnm = include_str!("../../../../runtime/guests/orbis/gnm.c");
    let vs = gnm
        .split_once("{0x2c4a, ")
        .unwrap()
        .1
        .split_once('}')
        .unwrap()
        .0
        .parse::<u32>()
        .unwrap();
    let (sampled, bare) = gnm
        .split_once("rl_orbis_pm4_reg(p, 0x2c0a) != (ps->user_sgprs ? ")
        .unwrap()
        .1
        .split_once(')')
        .unwrap()
        .0
        .split_once(" : ")
        .unwrap();
    let ps = |s: &str| {
        let num = s.trim_end_matches('u');
        num.strip_prefix("0x").map_or_else(
            || num.parse::<u32>().unwrap(),
            |hex| u32::from_str_radix(hex, 16).unwrap(),
        )
    };
    for (pixel, sample, bits) in [
        (false, false, vs),
        (true, false, ps(bare)),
        (true, true, ps(sampled)),
    ] {
        let vgprs = ((bits & 63) + 1) * 4;
        let sgprs = (((bits >> 6) & 15) + 1) * 8;
        for (scalar, n) in [(false, vgprs), (true, sgprs)] {
            for k in [n - 1, n] {
                let mut code = vec![0xbefc03ff, k];
                if scalar {
                    let source = if sample { 12 } else { 2 };
                    code.extend([
                        0xbe800380 | (source << 16),
                        0xbe803000 | source,
                        0x7e000200 | k,
                    ]);
                } else {
                    code.extend([0x7e020280, 0x7e008501]);
                }
                if sample {
                    code.extend([
                        if scalar { 0x7e020300 } else { 0x7e020300 | k },
                        0x7e000280,
                        0xf09c0f00,
                        0x00400400,
                        0xbf8c0000,
                        0xf800180f,
                        0x07060504,
                    ]);
                } else {
                    code.extend([
                        if pixel { 0xf800180f } else { 0xf80008cf },
                        if scalar { 0 } else { k * 0x01010101 },
                    ]);
                }
                code.push(0xbf810000);
                assert_eq!(
                    lower(&code, pixel).is_ok(),
                    k < n,
                    "{pixel} {sample} {scalar} {k}"
                );
            }
        }
    }
}
#[test]
fn gfx7_wave_saveexec_rejects_undefined_inputs() {
    use relift_gpu_amdgpu::gfx7::compute_wave;
    for opcode in 0x24..=0x2b {
        let word = 0xbe800000 | (opcode << 8);
        for field in [0x10004, 0x680004, 0x7e0004, 1, 7, 8, 106, 253, 254, 255] {
            assert!(compute_wave(&[word | field, 0xbf810000]).is_err());
        }
    }
    assert!(compute_wave(&[0x7e0202fd, 0xbf810000]).is_err());
}

#[test]
fn gfx7_wave_saveexec() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::gfx7::compute_wave;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    for opcode in 0x24..=0x2b {
        for (selector, src) in [
            (128, 0u64),
            (193, u64::MAX),
            (255, 0x80000001),
            (4, 0),
            (126, 0),
            (106, 0),
        ] {
            for flag in [false, true] {
                let mut code = vec![0xbe88047e, 0xbeea0404];
                if selector != 4 {
                    code.push(0xbefe0404);
                }
                let dst = if selector == 4 { 4 } else { 12 };
                code.push(0xbe800000 | (dst << 16) | (opcode << 8) | selector);
                if selector == 255 {
                    code.push(src as u32);
                }
                code.extend([
                    0xbe8a047e,
                    0xbefe0408,
                    0x7e040200 | dst,
                    0x7e060200 | (dst + 1),
                    0x7e08020a,
                    if flag { 0x7e0a02fd } else { 0x7e0a020b },
                    0xe0782000,
                    0x80000200,
                    0xbf8c0000,
                    0xbf810000,
                ]);
                let spv = compute_wave(&code).unwrap();
                spirv_val(&spv);
                for old in [
                    0u64,
                    u64::MAX,
                    0x8000000000000000,
                    0x55555555aaaaaaaa,
                    0x0000000080000001,
                ] {
                    let mut abi = [0; ABI_WORDS as usize];
                    abi[..7].copy_from_slice(&[
                        0x10000,
                        16 << 16,
                        64,
                        0x77fac,
                        old as u32,
                        (old >> 32) as u32,
                        0,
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
                    let a = if matches!(selector, 4 | 126 | 106) {
                        old
                    } else {
                        src
                    };
                    let old = if selector == 4 { u64::MAX } else { old };
                    let new = [
                        a & old,
                        a | old,
                        a ^ old,
                        a & !old,
                        a | !old,
                        !(a & old),
                        !(a | old),
                        !(a ^ old),
                    ][opcode as usize - 0x24];
                    let last = if flag {
                        u32::from(new != 0)
                    } else {
                        (new >> 32) as u32
                    };
                    for record in got.mem.as_chunks::<4>().0 {
                        assert_eq!(
                            *record,
                            [old as u32, (old >> 32) as u32, new as u32, last],
                            "{opcode:x} {selector} {old:x} {flag}"
                        );
                    }
                }
            }
        }
    }
}
#[test]
fn gfx7_wave_carry_fields() {
    use relift_gpu_amdgpu::gfx7::compute_wave;
    let emit = |body: &[u32]| {
        let mut code = vec![0xbeea0404];
        code.extend(body);
        code.push(0xbf810000);
        compute_wave(&code)
    };
    for op in 0x25..=0x2a {
        let short = (op << 25) | 0x20000;
        let long = 0xd2000c01 | (op << 17);
        let args = 0x20100 | if op >= 0x28 { 4 << 18 } else { 0 };
        spirv_val(&emit(&[short | 255, 0xffffffff]).unwrap());
        for src in [128, 192, 193, 208, 240, 247, 256] {
            spirv_val(&emit(&[short | src]).unwrap());
            spirv_val(&emit(&[long, (args & !511) | src]).unwrap());
        }
        assert!(emit(&[short | 255]).is_err());
        for bit in [8, 15, 16] {
            assert!(emit(&[long | (1 << bit), args]).is_err());
        }
        for bit in 27..32 {
            assert!(emit(&[long, args | (1 << bit)]).is_err());
        }
        assert!(emit(&[long, args | (1 << 18)]).is_err());
        assert!(emit(&[long, (args & !511) | 255]).is_err());
        assert!(emit(&[long & !255, args]).is_err());
    }
}

#[test]
fn gfx7_wave_carry() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::gfx7::compute_wave;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    for op in 0x25..=0x2a {
        for long in [false, true] {
            for masked in [false, true] {
                let mut code = vec![0x7e020206, 0x7e040206, 0x7e0a0300, 0xbe88047e, 0xbeea0404];
                if masked {
                    code.push(0xbefe0404);
                }
                let dst = if long { 12 } else { 106 };
                if long {
                    let cin = if op >= 0x28 { 4 << 18 } else { 0 };
                    code.extend([
                        0xd2000002 | (op << 17) | (dst << 8),
                        0x100 | (0x101 << 9) | cin,
                    ]);
                } else {
                    code.push((op << 25) | 0x40300);
                }
                code.extend([
                    0xbefe0408,
                    0x7e060200 | dst,
                    0x7e080200 | (dst + 1),
                    0xe0782000,
                    0x80000200,
                    0xbf8c0000,
                    0xbf810000,
                ]);
                let spv = compute_wave(&code).unwrap();
                spirv_val(&spv);
                for (carry, rhs) in [
                    (0u64, 0u32),
                    (u64::MAX, u32::MAX),
                    (0x8000000180000001, 0xffffffe0),
                    (0xaaaaaaaa55555555, 31),
                    (0x55555555aaaaaaaa, 0),
                ] {
                    let mut abi = [0; ABI_WORDS as usize];
                    abi[..7].copy_from_slice(&[
                        0x10000,
                        16 << 16,
                        64,
                        0x77fac,
                        carry as u32,
                        (carry >> 32) as u32,
                        rhs,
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
                    let mut flags = 0u64;
                    let mut expected = [rhs; 64];
                    for (lane, word) in expected.iter_mut().enumerate() {
                        let bit = carry >> lane & 1;
                        if masked && bit == 0 {
                            continue;
                        }
                        let c = if op >= 0x28 { bit as i64 } else { 0 };
                        let a = lane as i64;
                        let b = i64::from(rhs);
                        let result = match op {
                            0x25 | 0x28 => a + b + c,
                            0x26 | 0x29 => a - b - c,
                            _ => b - a - c,
                        };
                        if u32::try_from(result).is_err() {
                            flags |= 1u64 << lane;
                        }
                        *word = result as u32;
                    }
                    for (lane, record) in got.mem.as_chunks::<4>().0.iter().enumerate() {
                        assert_eq!(
                            *record,
                            [
                                expected[lane],
                                flags as u32,
                                (flags >> 32) as u32,
                                lane as u32
                            ],
                            "op {op:x} long {long} masked {masked} carry {carry:x} lane {lane}"
                        );
                    }
                }
            }
        }
    }
}

#[test]
fn gfx7_integer_cmpx_operands() {
    use relift_gpu_amdgpu::gfx7::compute_wave;
    for base in [0x90, 0xb0, 0xd0, 0xf0] {
        let short = 0x7c000000 | ((base + 1) << 17);
        let long = 0xd0000000 | ((base + 1) << 17);
        let emit = |body: &[u32]| {
            let mut code = vec![0x7e020204];
            code.extend(body);
            code.push(0xbf810000);
            compute_wave(&code)
        };
        for src in [0, 2, 4, 126, 128, 192, 193, 208, 240, 247, 256] {
            spirv_val(&emit(&[short | src]).unwrap());
            spirv_val(&emit(&[long | 102, 0x100 | (src << 9)]).unwrap());
        }
        for dst in (0..=102).step_by(2).chain([106, 126]) {
            assert!(emit(&[long | dst, 0x100 | (0x100 << 9)]).is_ok());
        }
        for bit in 8..17 {
            assert!(emit(&[long | (1 << bit), 0x20100]).is_err());
        }
        for bit in 18..32 {
            assert!(emit(&[long, 0x20100 | (1 << bit)]).is_err());
        }
        for args in [0x200ff, 0x1fe00, 2 << 9, 0x201ff] {
            assert!(emit(&[long, args]).is_err());
        }
        for dst in [1, 104, 108, 124, 255] {
            assert!(emit(&[long | dst, 0x20100]).is_err());
        }
        assert!(emit(&[short | 255]).is_err());
        assert_eq!(emit(&[short | 1]).is_err(), base & 32 != 0);
        spirv_val(&emit(&[short | 255, 0x80000000]).unwrap());
    }
}

#[test]
fn gfx7_integer_cmpx() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::gfx7::compute_wave;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    for base in [0x90, 0xb0, 0xd0, 0xf0] {
        for predicate in 0..8 {
            let op = base + predicate;
            for long in [false, true] {
                let mut words = vec![0x7e020204, 0x7e040206, 0x7e060205, 0xbe88047e, 0xbefe0404];
                let dst = if long { 12 } else { 106 };
                if long {
                    words.extend([0xd0000000 | (op << 17) | dst, 0x100 | (0x102 << 9)]);
                } else {
                    words.push(0x7c000500 | (op << 17));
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
                for (mask, rhs) in [
                    (0u64, 0u32),
                    (u64::MAX, 32),
                    (0x8000000180000001, 0xffffffff),
                    (0x80000000ffffffff, 31),
                    (0x7fffffffffffffff, 0x80000000),
                ] {
                    let mut abi = [0; ABI_WORDS as usize];
                    abi[..7].copy_from_slice(&[
                        0x10000,
                        16 << 16,
                        64,
                        0x77fac,
                        mask as u32,
                        (mask >> 32) as u32,
                        rhs,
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
                    let mut expected = 0u64;
                    for lane in 0..64u32 {
                        let left = (mask << 32) | u64::from(lane);
                        let right = (mask & 0xffffffff00000000) | u64::from(rhs);
                        let order = match base {
                            0x90 => (lane as i32).cmp(&(rhs as i32)),
                            0xb0 => (left as i64).cmp(&(right as i64)),
                            0xd0 => lane.cmp(&rhs),
                            _ => left.cmp(&right),
                        };
                        if [
                            false,
                            order.is_lt(),
                            order.is_eq(),
                            order.is_le(),
                            order.is_gt(),
                            order.is_ne(),
                            order.is_ge(),
                            true,
                        ][predicate as usize]
                        {
                            expected |= mask & (1u64 << lane);
                        }
                    }
                    let lo = expected as u32;
                    let hi = (expected >> 32) as u32;
                    for record in got.mem.as_chunks::<4>().0 {
                        assert_eq!(
                            *record,
                            [lo, hi, lo, hi],
                            "op {op:x}, long {long}, mask {mask:x}"
                        );
                    }
                }
            }
        }
    }
}

#[test]
fn gfx7_compute_masks() {
    use super::common::Invocation;
    use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_MEMORY_BASE, ABI_WORDS, Options};
    let mut opts = Options::compute_wave(7, [64, 1, 1], 0, 0);
    opts.wave64 = true;
    for op in [1, 17] {
        for long in [false, true] {
            let mut words = vec![0x7e022300, 0x7e040206, 0xbe88047e, 0xbefe0404];
            let dst = if long { 12 } else { 106 };
            if long {
                words.extend([0xd0000000 | (op << 17) | dst, 0x101 | (0x102 << 9)]);
            } else {
                words.push(0x7c000501 | (op << 17));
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
            for bad in [
                0x7e002300, 0xbe89047e, 0x7e02026a, 0xd0000000, 0xe0782000, 0xbf810000,
            ] {
                assert!(relift_gpu_amdgpu::gfx7::compute_wave(&[bad, 0xbf810000]).is_err());
            }
            let spv = relift_gpu_amdgpu::gfx7::compute_wave(&words).unwrap();
            spirv_val(&spv);
            for mask in [0u64, u64::MAX, 0x8000000180000001, 0x923456789abcdef0] {
                let mut abi = [0; ABI_WORDS as usize];
                abi[..7].copy_from_slice(&[
                    0x10000,
                    16 << 16,
                    64,
                    0x77fac,
                    mask as u32,
                    (mask >> 32) as u32,
                    33f32.to_bits(),
                ]);
                abi[ABI_MEMORY_BASE as usize] = 0x10000;
                let inv = Invocation {
                    abi,
                    mem: vec![0xdeadbeef; 256],
                    inputs: vec![],
                    outputs: vec![],
                };
                let ran = wave::run(&spv, &opts, &inv);
                assert_eq!(ran.abi[ABI_FAULT as usize], 0);
                let mut invalid = inv;
                invalid.abi[2] = 63;
                let rejected = wave::run(&spv, &opts, &invalid);
                assert_eq!(
                    rejected.abi[ABI_FAULT as usize],
                    relift_gpu_amdgpu::lower::fault::RESOURCE
                );
                assert_eq!(rejected.mem, invalid.mem);
                let pass = mask & 0x1ffffffff;
                let exec = if op == 17 { pass } else { mask };
                for &pair in ran.mem.as_chunks::<4>().0 {
                    assert_eq!(
                        pair,
                        [
                            pass as u32,
                            (pass >> 32) as u32,
                            exec as u32,
                            (exec >> 32) as u32
                        ]
                    );
                }
            }
        }
    }
}

#[test]
fn gfx7_byte_conversions() {
    for opcode in 0x191..=0x194 {
        let shader = |modifiers: u32, args: u32| {
            let mut code = PS.to_vec();
            code.splice(2..2, [0xd0000001 | (opcode << 17) | modifiers, args]);
            lower(&code, true)
        };
        for scale in 0..4 {
            for clamp in [0, 0x800] {
                spirv_val(&shader(clamp, 0x101 | (scale << 27)).unwrap());
            }
        }
        for bit in (8..11).chain(12..17) {
            assert!(shader(1 << bit, 0x101).is_err());
        }
        for bit in (9..27).chain(29..32) {
            assert!(shader(0, 0x101 | (1 << bit)).is_err());
        }
    }
}
#[test]
fn gfx7_float_masks() {
    let shader = |words: &[u32]| {
        let mut code = PS[..2].to_vec();
        code.extend(words);
        code.extend(&PS[2..]);
        lower(&code, true)
    };
    let cmpx = 0x7c220301;
    let save = 0xbe8e047e;
    let restore = 0xbefe040e;
    spirv_val(&shader(&[save, cmpx, 0x7e040281, restore]).unwrap());
    assert!(shader(&[save, cmpx]).is_err());
    assert!(shader(&[save, cmpx, 0x7e040281]).is_err());
    assert!(shader(&[save, cmpx, 0x7e040281, 0xbefe040c]).is_err());
    spirv_val(&shader(&[0x7c100301]).unwrap());
    assert!(
        shader(&[0x7c020301, 0xbe81036a])
            .unwrap_err()
            .contains("cross-lane")
    );
    for bit in 10..17 {
        assert!(shader(&[0xd002006a | (1 << bit), 0x20301]).is_err());
    }
    for bit in 18..29 {
        assert!(shader(&[0xd002006a, 0x20301 | (1 << bit)]).is_err());
    }
    assert!(shader(&[0xd002006a, 0x80020301]).is_err());
}

const VS: &[u32] = &[
    0x7e0202f2, 0x7e040280, 0x7d040081, 0x000802f3, 0x7d040082, 0x000a02f3, 0xf80008cf, 0x01020504,
    0xbf810000,
];
const PS: &[u32] = &[0x7e0202f2, 0x7e040280, 0xf800180f, 0x01020201, 0xbf810000];

/// AMD Sea Islands ISA 1.3 chapter 13: SOPP, VOP1, VOP3a and DS.
#[test]
fn gfx7_nops_preserve_lanes_and_consume_their_own_words() {
    for opcode in [
        &[0xbf800000][..],
        &[0xbf800007],
        &[0x7e000000],
        &[0x7efe0101],
        &[0x7efe00ff, 0xbf810000],
        &[0xd3000000, 0],
        &[0xd30000ff, 0x04060301],
        &[0xd85255aa, 0x01020304],
        &[0xd8500000, 0],
        &[0xd8500000, 0xbf810000],
    ] {
        for (code, pixel) in [(VS, false), (PS, true)] {
            let expected = lower(code, pixel).unwrap();
            let mut end = code.to_vec();
            *end.last_mut().unwrap() = 0xbf81ffff;
            assert_eq!(lower(&end, pixel).unwrap(), expected);
            for index in 0..=code.len() - 3 {
                let mut padded = code.to_vec();
                padded.splice(index..index, opcode.iter().copied());
                assert_eq!(
                    relift_gpu_amdgpu::gfx7::program_words(&padded),
                    Some(padded.len())
                );
                assert_eq!(lower(&padded, pixel).unwrap(), expected);
            }
            if opcode.len() == 2 {
                let mut short = code.to_vec();
                short.insert(code.len() - 3, opcode[0]);
                assert!(lower(&short, pixel).is_err());
            }
        }
    }
}

/// Sea Islands 12-43, SOPP 12. With no pending operations all thresholds
/// pass. A lone VM read feeding the export must wait for VM_CNT zero.
#[test]
fn gfx7_waitcnt() {
    for lgkm in 0..32 {
        for exp in 0..8 {
            let wait = 0xbf8c0000 | (lgkm << 8) | (exp << 4);
            let mut fetch = [
                0xbe862104, 0xf80008cf, 0x04030201, 0xbf810000, 0xe00c2000, 0x80000100, wait,
                0xbe802006,
            ];
            let mut sample = [
                0x7e0002f0, 0x7e0202f0, 0xf09c0f00, 0x00400400, wait, 0xf800180f, 0x07060504,
                0xbf810000,
            ];
            for vm in 0..16 {
                let mut idle = PS.to_vec();
                idle.insert(0, wait | vm);
                assert_eq!(lower(&idle, true), lower(PS, true));
                sample[4] = wait | vm;
                fetch[6] = wait | vm;
                assert_eq!(lower(&sample, true).is_ok(), vm == 0);
                assert_eq!(relift_gpu_amdgpu::gfx7::has_sample(&sample), vm == 0);
                assert_eq!(lower(&fetch, false).is_ok(), vm == 0);
            }
        }
    }
}

/// CI ch. 13: short forms accept a literal, long forms occupy two
/// words and cannot consume a third. A literal may look like ENDPGM.
#[test]
fn gfx7_logic_forms() {
    for opcode in [0x181, 0x1b7, 0x1b8, 0x11b, 0x11c, 0x11d] {
        let unary = opcode >= 0x180;
        let short = if unary {
            0x7e060000 | ((opcode - 0x180) << 9)
        } else {
            ((opcode - 0x100) << 25) | 0x60200
        };
        let wide = 0xd0000003 | (opcode << 17);
        let rhs = if unary { 0 } else { 0x101 << 9 };
        for src in [0, 128, 192, 193, 208, 240, 247, 255, 257] {
            let mut code = vec![0xbe8003ff, 0xbf810000, 0x7e0202f2, short | src];
            if src == 255 {
                code.push(0xbf810000);
            }
            code.extend([0xf800180f, 0x03030303, 0xbf810000]);
            assert_eq!(
                relift_gpu_amdgpu::gfx7::program_words(&code),
                Some(code.len())
            );
            let result = lower(&code, true).unwrap();
            spirv_val(&result);
            code.splice(3..code.len() - 3, [wide, rhs | src]);
            if src == 255 {
                assert!(lower(&code, true).is_err());
            } else {
                assert_eq!(lower(&code, true).unwrap(), result);
            }
            code[3] |= 0x800;
            assert!(lower(&code, true).is_err());
        }
    }
}
/// Sea Islands 13-5 through 13-12: short scalar pairs share one optional
/// trailing literal. SOPK embeds the immediate even when it ends in 0xff.
#[test]
fn gfx7_scalar_unary_forms() {
    for op in (3..=30).chain([44, 45]) {
        for src in [0, 128, 192, 193, 208, 240, 247, 253, 255] {
            let mut code = vec![
                0xbe800381,
                0xbe810382,
                0xbf008080,
                0xbe800000 | (op << 8) | src,
            ];
            if src == 255 {
                code.push(0xbf810000);
            }
            code.extend([0x7e000200, 0xf800180f, 0, 0xbf810000]);
            assert_eq!(
                relift_gpu_amdgpu::gfx7::program_words(&code),
                Some(code.len())
            );
            spirv_val(&lower(&code, true).unwrap());
        }
    }
    for bad in [
        0xbe812d80, 0xbe810a80, 0xbe810480, 0xbe800401, 0xbe80047c, 0xbe80056a, 0xbe8006fd,
        0xbe801b80, 0xbe8007ff,
    ] {
        assert!(lower(&[bad, 0x7e000280, 0xf800180f, 0, 0xbf810000], true).is_err());
    }
}

#[test]
fn gfx7_scalar_compare_forms() {
    let check = |ops: &[u32]| {
        let mut code = vec![0xbe800381, 0xbe810382];
        code.extend(ops);
        code.extend([0x7e000202, 0xf800180f, 0, 0xbf810000]);
        assert_eq!(
            relift_gpu_amdgpu::gfx7::program_words(&code),
            Some(code.len())
        );
        spirv_val(&lower(&code, true).unwrap());
    };
    for op in 0..12 {
        let cmp = 0xbf000000 | (op << 16);
        for args in [0x0100, 0x8180, 0x01ff, 0xff00, 0xffff] {
            let mut ops = vec![cmp | args];
            if args & 255 == 255 || args >> 8 == 255 {
                ops.push(0xbf810000);
            }
            ops.push(0x85020100);
            check(&ops);
        }
        if op < 11 {
            for imm in [0, 1, 0x7fff, 0x8000, 0xffff] {
                check(&[0xb0000000 | ((op + 3) << 23) | imm, 0x85020100]);
            }
        }
    }
    for args in [0x0100, 0xc180, 0x01ff, 0xff00, 0xffff] {
        let mut ops = vec![0xbf000100, 0x85020000 | args];
        if args & 255 == 255 || args >> 8 == 255 {
            ops.push(0xbf810000);
        }
        check(&ops);
    }
    for bad in [0x85028080, 0xbf0000ff, 0xbf000180, 0xb7000001] {
        let mut code = PS.to_vec();
        code.insert(2, bad);
        assert!(lower(&code, true).is_err());
    }
}

/// Sea Islands 13-4 through 13-5. SSRC0 or SSRC1 can select the
/// optional trailing literal. Either source can alias SDST.
#[test]
fn gfx7_scalar_integer_forms() {
    for op in [
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 39, 40,
        44,
    ] {
        for args in [0x0100, 0x0081, 0x8180, 0x01ff, 0xff00, 0xffff] {
            let mut code = vec![
                0xbe800381,
                0xbe810382,
                0xbf000100,
                0x80000000 | (op << 23) | args,
            ];
            if args & 255 == 255 || args >> 8 == 255 {
                code.push(0xbf810000);
            }
            code.extend([0x7e000200, 0xf800180f, 0, 0xbf810000]);
            assert_eq!(
                relift_gpu_amdgpu::gfx7::program_words(&code),
                Some(code.len())
            );
            spirv_val(&lower(&code, true).unwrap());
        }
    }
    for op in [11, 15, 17, 19, 21, 23, 25, 27, 29, 31, 33, 35, 37, 41, 42] {
        let instruction = 0x80000000 | (op << 23);
        let mut code = vec![
            0xbe800381,
            0xbe810382,
            0xbf008080,
            instruction,
            0x7e000201,
            0xf800180f,
            0,
            0xbf810000,
        ];
        spirv_val(&lower(&code, true).unwrap());
        code[3] |= 1 << 16;
        assert!(lower(&code, true).is_err());
    }
    for op in [4, 5, 11, 12, 13, 43] {
        let mut code = PS.to_vec();
        code.insert(0, 0x80008180 | (op << 23));
        assert!(lower(&code, true).is_err());
    }
}

#[test]
fn gfx7_pair_shifts() {
    for op in 0x161u32..=0x163 {
        let shift = |dst: u32, src: u32| {
            let mut code = PS[..2].to_vec();
            code.extend([0xbe800381, 0xbe810382, 0xd0000000 | (op << 17) | dst, src]);
            code.extend(&PS[2..]);
            lower(&code, true)
        };
        for src in [0x101, 0, 128, 193, 242] {
            spirv_val(&shift(1, src | (0x102 << 9)).unwrap());
        }
        for src in [1, 0x102, 0x1ff, 255, 0x40101, 0x80000101] {
            assert!(shift(1, src).is_err());
        }
        for dst in [255, 257, 0x801] {
            assert!(shift(dst, 0x101).is_err());
        }
    }
}

/// VS swaps PC into s[6:7], fetches one XYZW at index v0 and returns.
#[test]
fn gfx7_fetch_subroutine() {
    let code = [
        0xbe862104, 0xf80008cf, 0x04030201, 0xbf810000, 0xe00c2000, 0x80000100, 0xbf8c0000,
        0xbe802006,
    ];
    spirv_val(&lower(&code, false).unwrap());
    assert!(lower(&code, true).is_err());
    for i in 0..code.len() {
        assert!(lower(&code[..i], false).is_err());
    }
    for i in [0, 4, 5, 6, 7] {
        let mut bad = code;
        bad[i] ^= 1;
        assert!(lower(&bad, false).is_err());
    }
}

/// Sea Islands table 12.12: sample base level, all four channels.
#[test]
fn gfx7_sample_level_zero() {
    let code = [
        0x7e0002f0, 0x7e0202f0, 0xf09c0f00, 0x00400400, 0xbf8c0000, 0xf800180f, 0x07060504,
        0xbf810000,
    ];
    spirv_val(&lower(&code, true).unwrap());
    for (index, bit) in [(2, 8), (2, 12), (2, 15), (2, 18), (3, 16), (3, 21), (4, 0)] {
        let mut bad = code;
        bad[index] ^= 1 << bit;
        assert!(lower(&bad, true).is_err());
    }
}

#[test]
fn gfx7_two_per_lane_vcc_selections_and_red() {
    for (code, pixel) in [(VS, false), (PS, true)] {
        let shader = lower(code, pixel).unwrap();
        spirv_val(&shader);
        assert!(lower(code, !pixel).is_err());
        for n in 0..code.len() {
            assert!(lower(&code[..n], pixel).is_err());
        }
    }
    assert!(lower(&VS[3..], false).is_err());
    let mut bad = VS.to_vec();
    bad[2] = 0xbf820000;
    assert!(lower(&bad, false).is_err());
    bad[2] = 0x7e0c0280;
    assert!(lower(&bad, false).unwrap_err().contains("VCC"));
    for bit in [0, 4, 10, 11, 12, 13, 26] {
        let mut bad = PS.to_vec();
        bad[2] ^= 1 << bit;
        assert!(lower(&bad, true).is_err());
    }
}
