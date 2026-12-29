use crate::common::*;
use relift_gpu_amdgpu::{
    Decode, Isa,
    lower::{Options, fault, lower_ps5_live_v1},
};
use relift_gpu_spvi::{Memory, Module, Run};

const COPY: &[u32] = &[
    0xf4000202, 0xfa000008, 0xbf8c0000, 0x7e020208, 0xe0700000, 0x80000100, 0xbbfd0000, 0xdc308000,
    0x02040000, 0xbf8c0000, 0xdc708004, 0x00040200, 0xbbfd0000, 0xbf810000,
];
fn run_live(code: &[u32], abi: &[u32], mem: &[u32]) -> (Vec<u32>, Vec<u32>) {
    let mut o = Options::compute_wave(8, [1, 1, 1], 0, 0);
    o.wave64 = true;
    run_live_with(code, abi, mem, &o)
}
fn run_live_with(code: &[u32], abi: &[u32], mem: &[u32], o: &Options) -> (Vec<u32>, Vec<u32>) {
    let p = Isa::Ps5.decode_all(code).unwrap();
    let spv = lower_ps5_live_v1(&p, o).unwrap();
    spirv_val(&spv);
    let m = Module::parse(&spv);
    let mut env = env();
    let a = 0x10000;
    let b = 0x20000;
    env.uniforms.insert((0, 0), a);
    env.uniforms.insert((0, 1), b);
    let bytes = |w: &[u32]| w.iter().flat_map(|x| x.to_le_bytes()).collect();
    let mut r = Run::new(
        &m,
        &env,
        Memory {
            regions: vec![(a, bytes(abi)), (b, bytes(mem))],
        },
    );
    r.main();
    let mut read = |at, n| {
        (0..n)
            .map(|j| r.mem.read(at + 4 * j as u64, 4) as u32)
            .collect()
    };
    (read(a, abi.len()), read(b, mem.len()))
}
#[test]
fn ps5_guarded_image_load_256b_s_exact() {
    const PAGE: usize = 4096;
    for (x, y, unorm, expected) in [
        (1, 2, 0, [0x3f00_2010, 0x3f80_2010]),
        (6, 5, 1, [0x3f00_5060, 0x3f80_5060]),
        (7, 5, 0, [0, 0]),
        (6, 6, 1, [0, 0]),
    ] {
        let mut code = vec![
            0xf40c0402,
            0xfa000000,
            0xbf8cc07f,
            0x7e0202ff,
            x,
            0x7e0402ff,
            y,
            0x7e060280,
            0xf0000308 | (unorm << 12),
            0x00040401,
            0xbf8c3f70,
        ];
        for n in 0..2 {
            code.extend(global(28, 0, 3, 4 + n, 0, (4 * n) as i32));
        }
        code.extend([0xbbfd0000, 0xbf810000]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let o = Options::compute_wave(8, [1, 1, 1], 0, 0);
        let spv = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &o).unwrap();
        spirv_val(&spv);
        let mut abi = [0u32; 45];
        abi[4] = 0x4000;
        abi[42] = 1;
        let mut mem = vec![0x5757_5757u32; PAGE * 3];
        mem[PAGE..PAGE + 8].copy_from_slice(&[
            0x80,
            (77 << 20) | (2 << 30),
            0x8001_4001,
            0x9010_0fac,
            0,
            0,
            0,
            0,
        ]);
        for ty in 0..6 {
            for tx in 0..7 {
                let tile = (ty / 4) * 2 + tx / 4;
                let el = 16 * tile + 4 * (tx % 4) + ty % 4;
                let word = 2 * PAGE + 4 * el;
                let tag = ((ty << 12) | (tx << 4)) as u32;
                mem[word] = 0x3f00_0000 + tag;
                mem[word + 1] = 0x3f80_0000 + tag;
            }
        }
        let bytes = |words: &[u32]| words.iter().flat_map(|v| v.to_le_bytes()).collect();
        let mut env = env();
        env.uniforms.insert((0, 0), 0x10000);
        env.uniforms.insert((0, 1), 0x20000);
        let mut result = relift_gpu_spvi::group::run_workgroup(
            &spv,
            &env,
            &Memory { regions: vec![] },
            Memory {
                regions: vec![(0x10000, bytes(&abi)), (0x20000, bytes(&mem))],
            },
            [1, 1, 1],
            1,
            1_000_000,
        )
        .unwrap();
        assert_eq!(result.mem.read(0x10000 + 33 * 4, 4), 0);
        for (n, expected) in expected.into_iter().enumerate() {
            assert_eq!(result.mem.read(0x20000 + 4 * n as u64, 4), expected);
        }
        assert_eq!(result.mem.read(0x20008, 4), 0x5757_5757);
    }
}

#[test]
fn ps5_live_store_load_and_first_miss() {
    let mut abi = [0; 42];
    abi[..6].copy_from_slice(&[0xffff_fff8, 1, 4, 0x31014004, 0xffff_fff8, 1]);
    abi[36] = abi[0];
    abi[37] = abi[1];
    let mem = [1, 2, 37];
    let (a, m) = run_live(COPY, &abi, &mem);
    assert_eq!(a[33], 0);
    assert_eq!(m, [37, 37, 37]);
    assert_eq!(&a[38..], &[0; 4]);
    abi[3] = 0x31014fac;
    let (a, m) = run_live(COPY, &abi, &mem);
    assert_eq!(a[33], 0);
    assert_eq!(m, [37, 37, 37]);
    abi[2] = 0;
    let (a, m) = run_live(COPY, &abi, &[29, 2, 37]);
    assert_eq!(a[33], 0);
    assert_eq!(m, [29, 29, 37]);
    abi[0] = 4;
    abi[1] = 2;
    let (a, m) = run_live(COPY, &abi, &mem);
    assert_eq!(a[33], 0);
    assert_eq!(m, [1, 1, 37]);
    abi[2] = 4;
    let (a, m) = run_live(COPY, &abi, &mem);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 4, 2, 4]);
    assert_eq!(m, [1, 1, 37]);
    abi[4] = 16;
    abi[5] = 2;
    let (a, _) = run_live(COPY, &abi, &mem);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 24, 2, 4]);
}
#[test]
fn ps5_live_wrap_and_bad_descriptor_do_not_claim() {
    let mut abi = [0; 42];
    abi[..6].copy_from_slice(&[0, 0, 4, 0x31014004, 0xffff_fff8, 0xffff]);
    let mem = [0, 0];
    abi[36] = abi[4];
    abi[37] = abi[5];
    abi[2] = 0;
    let (a, _) = run_live(COPY, &abi, &mem);
    assert_eq!(a[33], fault::WRAP);
    assert_eq!(&a[38..], &[0; 4]);
    abi[4] = 0;
    abi[5] = 0;
    abi[36] = 0;
    abi[37] = 0;
    abi[2] = 4;
    for (bit, reason) in [
        (23, fault::ADD_TID),
        (19, fault::RESERVED),
        (25, fault::RESERVED),
        (26, fault::RESERVED),
        (27, fault::RESERVED),
        (30, fault::BUFFER_TYPE),
    ] {
        abi[3] = 0x31014fac ^ (1 << bit);
        let (a, m) = run_live(COPY, &abi, &[5, 2, 9]);
        assert_eq!(a[33], fault::RESOURCE | reason);
        assert_eq!(&a[38..], &[0; 4]);
        assert_eq!(m, [5, 5, 9]);
    }
    abi[3] = 0x30000fac;
    let (a, m) = run_live(COPY, &abi, &[5, 2, 9]);
    assert_eq!(a[33], fault::RESOURCE | fault::BUFFER_FORMAT);
    assert_eq!(m, [5, 5, 9]);
    abi[3] = 0x31014004;
    for bit in [30, 31] {
        abi[1] = 1 << bit;
        let (a, _) = run_live(COPY, &abi, &[5, 2, 9]);
        assert_eq!(a[33], fault::RESOURCE | (1 << 17));
    }
    abi[1] = 1 << 16;
    let (a, _) = run_live(COPY, &abi, &[5, 2, 9]);
    assert_eq!(a[33], fault::RESOURCE);
}
#[test]
fn ps5_live_rejects_unsupported_address_modes() {
    let o = Options::compute_wave(7, [1, 1, 1], 0, 0);
    for (index, mask) in [(5, 1 << 24), (1, 1 << 20)] {
        let mut code = COPY.to_vec();
        code[index] ^= mask;
        let p = Isa::Ps5.decode_all(&code).unwrap();
        assert!(lower_ps5_live_v1(&p, &o).is_err(), "{index} {mask}");
    }
    let p = Isa::Ps5.decode_all(COPY).unwrap();
    assert!(lower_ps5_live_v1(&p, &Options::compute_wave(7, [33, 1, 1], 0, 0)).is_err());
}
#[test]
fn ps5_live_indirect_scalar_buffer_stride() {
    let mut abi = [0u32; 42];
    abi[2] = 16;
    let mut mem = [0x5757_5757u32; 48];
    for (n, word) in mem[16..].iter_mut().enumerate() {
        *word = 0x1234_0000 | n as u32;
    }
    for (stride, records, span) in [(32, 2, 64), (32, 3, 96), (0, 64, 64), (1, 64, 64)] {
        for (op, count) in [(8, 1), (9, 2), (10, 4)] {
            for (offset, swizzle, expected_fault) in [
                (span - 4 * count, 0, 0),
                (span - 4 * count + 4, 0, fault::RESOURCE),
                (0, 1 << 30, fault::RESOURCE | fault::SWIZZLE),
                (0, 1 << 31, fault::RESOURCE | fault::SWIZZLE),
            ] {
                mem[4..8].copy_from_slice(&[64, (stride << 16) | swizzle, records, 0x5204]);
                let (a, m) = run_live_scalar_buffer(op, count, offset as i32, &abi, &mem);
                assert_eq!(
                    a[33], expected_fault,
                    "records={records}, stride={stride}, op={op}, offset={offset}, swizzle={swizzle:#x}"
                );
                let expected = if expected_fault == 0 {
                    let start = 16 + offset as usize / 4;
                    &mem[start..start + count as usize]
                } else {
                    &[0; 4][..count as usize]
                };
                assert_eq!(&m[..count as usize], expected);
                assert_eq!(m[8], mem[8]);
            }
        }
    }
    mem[4..8].copy_from_slice(&[64, 32 << 16, 1 << 27, 0x5204]);
    let (a, m) = run_live_scalar_buffer(10, 4, 0, &abi, &mem);
    assert_eq!(a[33], 0);
    assert_eq!(&m[..4], &mem[16..20]);
}

fn run_live_scalar_buffer(
    op: u32,
    count: u32,
    offset: i32,
    abi: &[u32],
    mem: &[u32],
) -> (Vec<u32>, Vec<u32>) {
    let mut code = smem(2, 4, 1, 125, 0);
    code.push(0xbf8c0000);
    code.extend(smem(op, 8, 2, 125, offset));
    code.extend([0xbf8c0000, 0x7e020280]);
    for n in 0..count {
        code.push(0x7e040200 | (8 + n));
        code.extend(global(28, 0, 1, 2, 0, (4 * n) as i32));
    }
    code.extend([0xbbfd0000, 0xbf810000]);
    run_live(&code, abi, mem)
}

#[test]
fn ps5_live_indirect_untyped_structured_dwords() {
    let mut abi = [0u32; 42];
    abi[2] = 16;
    let mut mem = [0x5757_5757; 48];
    for (n, word) in mem[16..].iter_mut().enumerate() {
        *word = 0x1234_0000 | n as u32;
    }
    for records in [2u32, 3] {
        for word3 in [0x0101_4004, 0x0000_5204] {
            mem[4..8].copy_from_slice(&[64, 32 << 16, records, word3]);
            for (op, count) in [(12, 1), (13, 2), (15, 3), (14, 4)] {
                for (index, offset) in [(records - 1, 0), (records, 0), (0, 28), (0, 32)] {
                    let mut code = smem(2, 4, 1, 125, 0);
                    code.extend([0xbf8c0000, 0x7e0202ff, index, 0x7e0402ff, offset]);
                    code.extend([0xe0003000 | (op << 18), 0x80010401, 0xbf8c0000]);
                    code.push(0x7e060280);
                    for n in 0..count {
                        code.extend(global(28, 0, 3, 4 + n, 0, (4 * n) as i32));
                    }
                    code.extend([0xbbfd0000, 0xbf810000]);
                    let (a, m) = run_live(&code, &abi, &mem);
                    assert_eq!(
                        a[33], 0,
                        "word3={word3:#x}, records={records}, op={op}, index={index}, offset={offset}"
                    );
                    for n in 0..count {
                        let at = offset + 4 * n;
                        let expected = if index < records && at < 32 {
                            mem[(16 + 8 * index + at / 4) as usize]
                        } else {
                            0
                        };
                        assert_eq!(m[n as usize], expected);
                    }
                    assert_eq!(m[8], mem[8]);
                }
            }
        }
    }
}

#[test]
fn ps5_live_linear_dword_address_modes() {
    let mut abi = [0; 42];
    let mem = [1, 2, 3, 4, 5, 6, 7, 8];
    abi[..8].copy_from_slice(&[0xffff_fff8, 1 | (8 << 16), 3, 0x01014004, 1, 4, 0x14, 2]);
    abi[36] = abi[0];
    abi[37] = 1;
    let mut code = [
        0x7e020204, 0x7e040205, 0x7e0602a5, 0xe0703000, 0x80000301, 0xbf810000,
    ];
    for (mode, address, index) in [(0, 1, 0), (0x1000, 2, 1), (0x2000, 1, 2), (0x3000, 1, 3)] {
        code[3] = 0xe0700000 | mode;
        code[4] = 0x80000300 | address;
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], 0);
        let mut expected = mem;
        expected[index] = 37;
        assert_eq!(m, expected);
    }
    code[3] = 0xe0703004;
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!((a[33], m), (0, mem.to_vec()));
    abi[3] = 0x11014004;
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!((a[33], m[4]), (0, 37));
    abi[4] = 3;
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!((a[33], m), (0, mem.to_vec()));
    assert_eq!(&a[38..], &[0; 4]);
    abi[3] = 0x21014004;
    let (a, _) = run_live(&code, &abi, &mem);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 24, 2, 4]);
    abi[2] = 0;
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!((a[33], m), (0, mem.to_vec()));
    abi[1] = 1;
    abi[2] = 8;
    abi[3] = 0x31014004;
    abi[5] = 0xffff_fffc;
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!((a[33], m), (0, mem.to_vec()));
    abi[5] = 0;
    abi[4] = 0;
    let load = [
        0x7e020204, 0x7e040205, 0xe0303004, 0x80000301, 0xbf8c0000, 0xdc708000, 0x00060300,
        0xbf810000,
    ];
    for (num, want) in [(8, 2), (7, 0)] {
        abi[2] = num;
        let (a, m) = run_live(&load, &abi, &mem);
        assert_eq!((a[33], m[7]), (0, want));
    }
}
#[test]
fn ps5_live_vector_dwords_check_each_component() {
    let mut abi = [0; 42];
    abi[3] = 0x31014fac;
    let mem = [1, 2, 3, 4, 5, 6, 7, 8];
    for (op, n) in [(13, 2usize), (15, 3), (14, 4)] {
        let load = 0xe0000000 | (op << 18);
        let store = load | 1 << 22;
        let mut code = [
            0x7e020290,
            load | 0x1000,
            0x80000101,
            0xbf8c0000,
            store,
            0x80000100,
            0xbf810000,
        ];
        abi[2] = 16 + 4 * n as u32 - 1;
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], 0);
        assert_eq!(&a[38..], &[0; 4]);
        let mut expected = mem;
        expected[..n - 1].copy_from_slice(&mem[4..4 + n - 1]);
        expected[n - 1] = 0;
        assert_eq!(m, expected);
        abi[2] += 1;
        let (a, _) = run_live(&code, &abi, &mem[..4 + n - 1]);
        assert_eq!(a[33], fault::OUTSIDE);
        assert_eq!(&a[38..], &[1, abi[2] - 4, 0, 4]);
        code[1] = load;
        code[4] = store | 16;
        abi[2] -= 1;
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], 0);
        let mut expected = mem;
        expected[4..4 + n - 1].copy_from_slice(&mem[..n - 1]);
        assert_eq!(m, expected);
        for j in [2, 5] {
            let mut bad = code;
            bad[j] = 0x8000ff00;
            let p = Isa::Ps5.decode_all(&bad).unwrap();
            assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [1, 1, 1], 0, 0)).is_err());
        }
    }
}
#[test]
fn ps5_live_unsigned_narrow_loads_end_exactly_at_the_bound() {
    let mut abi = [0; 42];
    abi[3] = 0x31014fac;
    let mem = [5, 0xface1234];
    for (op, bytes, value) in [(8, 1, 0xfa), (10, 2, 0xface)] {
        let code = [
            0xe0000000 | (op << 18) | (8 - bytes),
            0x80000100,
            0xbf8c0000,
            0xdc708000,
            0x00060100,
            0xbf810000,
        ];
        for (limit, expected) in [(8, value), (7, 0)] {
            abi[2] = limit;
            let (a, m) = run_live(&code, &abi, &mem);
            assert_eq!((a[33], m[0], m[1]), (0, expected, mem[1]));
        }
        abi[2] = 8;
        let (a, _) = run_live(&code, &abi, &mem[..1]);
        assert_eq!(a[33], fault::OUTSIDE);
        assert_eq!(&a[38..], &[1, 8 - bytes, 0, bytes]);
    }
    for op in [9, 11, 24, 26] {
        let p = Isa::Ps5
            .decode_all(&[0xe0000000 | (op << 18), 0x80000100, 0xbf810000])
            .unwrap();
        assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [1, 1, 1], 0, 0)).is_err());
    }
}
#[test]
fn ps5_live_xyz_uses_guarded_identity_and_whole_element_bounds() {
    let code = [
        0x7e020281, 0xe0082000, 0x80000101, 0xbf8c0000, 0xdc708000, 0x00060100, 0xdc708004,
        0x00060200, 0xdc708008, 0x00060300, 0xbf810000,
    ];
    let mut abi = [0; 42];
    abi[1] = 12 << 16;
    abi[2] = 2;
    let mem = [1, 2, 3, 0x7fc01234, 0x80000000, 0x00000001];
    for format in [72, 73, 74] {
        abi[3] = 0x01000fac | (format << 12);
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], 0);
        assert_eq!(&m[..3], &mem[3..]);
    }
    let (a, _) = run_live(&code, &abi, &mem[..5]);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 20, 0, 4]);
    abi[2] = 1;
    let (a, m) = run_live(&code, &abi, &mem[..3]);
    assert_eq!(a[33], 0);
    assert_eq!(m, [0; 3]);
    abi[2] = 2;
    for bad in [0x0104a0ac, 0x0104afad, 0x01014fac, 0x0004afac, 0x0104dfac] {
        abi[3] = bad;
        let (a, _) = run_live(&code, &abi, &mem[..3]);
        assert_eq!(a[33], fault::RESOURCE);
        assert_eq!(&a[38..], &[0; 4]);
    }
    abi[1] = 0;
    abi[2] = 11;
    abi[3] = 0x3104afac;
    let (a, m) = run_live(&code, &abi, &mem[..3]);
    assert_eq!(a[33], 0);
    assert_eq!(m, [0; 3]);
}
fn scalar_copy(op: u32, source: u32, offset: i32) -> Vec<u32> {
    let mut code = smem(op, 16, 0, source, offset);
    let last = 15 + (1 << (op - 8));
    code.extend([
        0xbf8c0000,
        0x7e020200 | last,
        0xdc708000,
        0x00060100,
        0xbbfd0000,
        0xbf810000,
    ]);
    code
}
#[test]
fn ps5_live_scalar_buffer_bounds_and_missing_backing() {
    let mem: Vec<_> = (0..17).map(|i| 0xabc00000 | i).collect();
    let mut abi = [0; 42];
    for op in 8..=12 {
        let code = scalar_copy(op, 125, 4);
        let n = 1 << (op - 8);
        for stride in [0u32, 1, 2] {
            abi[1] = stride << 16;
            abi[2] = (4 + 4 * n) / stride.max(1);
            let (a, m) = run_live(&code, &abi, &mem);
            assert_eq!((a[33], m[0]), (0, mem[n as usize]));
            let (a, _) = run_live(&code, &abi, &mem[..n as usize]);
            assert_eq!(a[33], fault::OUTSIDE);
            assert_eq!(&a[38..], &[1, 4 * n, 0, 4]);
            abi[2] -= 1;
            let (a, _) = run_live(&code, &abi, &mem[..n as usize]);
            assert_eq!(a[33], fault::RESOURCE);
            assert_eq!(&a[38..], &[0; 4]);
        }
    }
    let code = scalar_copy(8, 125, 4);
    abi[2] = 8;
    for (lo, hi, bits) in [(1, 0, 0), (0, 1 << 31, 1 << 17), (0, 1 << 30, 1 << 17)] {
        abi[0] = lo;
        abi[1] = hi;
        let (a, _) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], fault::RESOURCE | bits);
        assert_eq!(&a[38..], &[0; 4]);
    }
    for bad in [
        smem(8, 16, 1, 125, 4),
        smem(8, 16, 0, 125, -4),
        smem(8, 16, 0, 124, 4),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[bad])).unwrap();
        assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [1, 1, 1], 0, 0)).is_err());
    }
}
#[test]
fn ps5_live_scalar_buffer_vcc_offsets() {
    let mut abi = [0; 42];
    abi[2] = 16;
    let mem = [9, 15, 43, 77];
    for (source, want) in [(106, 43), (107, 77)] {
        let mut code = vec![0xbeea0384, 0xbeeb0388];
        code.extend(scalar_copy(8, source, 4));
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!((a[33], m[0]), (0, want));
        code[0] = 0xbeea03ff;
        code[1] = u32::MAX;
        code.insert(2, 0xbeeb036a);
        let (a, _) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], fault::RESOURCE);
        assert_eq!(&a[38..], &[0; 4]);
    }
}
#[test]
fn ps5_live_scalar_buffer_sgpr_offsets() {
    let mut abi = [0; 42];
    abi[2] = 16;
    abi[4] = 5;
    let mem = [7, 8, 9, 10];
    let code = scalar_copy(9, 4, 4);
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!((a[33], m[0]), (0, 10));
    abi[4] = u32::MAX;
    let (a, _) = run_live(&code, &abi, &mem);
    assert_eq!(a[33], fault::RESOURCE);
    assert_eq!(&a[38..], &[0; 4]);
    for bad in [
        smem(8, 16, 0, 4, -4),
        smem(8, 16, 0, 108, 4),
        smem(0, 16, 0, 4, 4),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[bad])).unwrap();
        assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [1, 1, 1], 0, 0)).is_err());
    }
}
#[test]
fn ps5_live_scalar_buffer_offset_sources_together() {
    let code = [
        0xbeea0384, 0xbeeb0388, 0xbe88038c, 0xf4200400, 0xfa000010, 0xf4200440, 0xd4000010,
        0xf4200480, 0xd6000010, 0xf42004c0, 0x10000010, 0xbf8c0000, 0x7e020210, 0x7e040211,
        0x7e060212, 0x7e080213, 0xe0780000, 0x80010100, 0xbbfd0000, 0xbf810000,
    ];
    let mut abi = [0; 42];
    abi[..8].copy_from_slice(&[0, 0, 32, 0x31014fac, 0, 0, 16, 0x31014fac]);
    let mem = [1, 2, 3, 4, 0xface1234, 6, 7, 8];
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!(a[33], 0);
    assert_eq!(m, [0xface1234, 6, 7, 8, 0xface1234, 6, 7, 8]);
    abi[2] = 31;
    let (a, _) = run_live(&code, &abi, &mem);
    assert_eq!(a[33], fault::RESOURCE);
    assert_eq!(&a[38..], &[0; 4]);
}
#[test]
fn ps5_guarded_two_wave_scalar_buffer_replaces_its_own_descriptor() {
    for limit in [64, 96] {
        let mut code = smem(2, 4, 1, 125, 0);
        code.push(0xbf8c0000);
        for (op, dst, offset) in [(8, 8, 0), (9, 10, 8), (10, 4, limit - 16)] {
            code.extend(smem(op, dst, 2, 125, offset));
            code.push(0xbf8c0000);
        }
        code.push(0x34020082);
        for (n, reg) in [8, 10, 11, 4, 5, 6, 7].into_iter().enumerate() {
            code.push(0x7e040200 | reg);
            code.extend(global(28, 0, 1, 2, 0, (512 * n) as i32 - 1536));
        }
        code.extend([0xbbfd0000, 0xbf810000]);
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let mut o = Options::compute_wave(4, [128, 1, 1], 1, 0);
        o.wave64 = true;
        let spv = relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &o).unwrap();
        spirv_val(&spv);
        let mut abi = [0u32; 43];
        abi[0] = 256 + 1536;
        abi[2] = 16;
        abi[42] = 1;
        let mut mem = [0x5757_5757u32; 4096];
        mem[4..8].copy_from_slice(&[64, 0, limit as u32, 0x31014fac]);
        let end = 16 + limit as usize / 4;
        for (n, word) in mem[16..end].iter_mut().enumerate() {
            *word = 0x1234_0000 | n as u32;
        }
        let bytes = |words: &[u32]| words.iter().flat_map(|v| v.to_le_bytes()).collect();
        let mut env = env();
        env.uniforms.insert((0, 0), 0x10000);
        env.uniforms.insert((0, 1), 0x20000);
        let mut result = relift_gpu_spvi::group::run_workgroup(
            &spv,
            &env,
            &Memory { regions: vec![] },
            Memory {
                regions: vec![(0x10000, bytes(&abi)), (0x20000, bytes(&mem))],
            },
            [2, 1, 1],
            1,
            1_000_000,
        )
        .unwrap();
        assert_eq!(result.mem.read(0x10000 + 33 * 4, 4), 0);
        let src = [16, 18, 19, end - 4, end - 3, end - 2, end - 1];
        for (n, index) in src.into_iter().enumerate() {
            for lane in 0..128 {
                let offset = 256 + 512 * n + 4 * lane;
                let got = result.mem.read(0x20000 + offset as u64, 4);
                assert_eq!(got, u64::from(mem[index]));
            }
        }
    }
}

#[test]
fn ps5_live_atomic_private_copy() {
    let mut abi = [0; 42];
    abi[..8].copy_from_slice(&[0, 0, 4, 0x31014fac, 4, 0, 4, 0x31014fac]);
    let mut code = [
        0x7e020206, 0xe0c84000, 0x80000100, 0xbf8c0000, 0xe0700000, 0x80010100, 0xbbfd0000,
        0xbf810000,
    ];
    for (op, expected) in [
        (0xe0c80000, 11),
        (0xe0cc0000, 3),
        (0xe0e40000, 4),
        (0xe0e80000, 7),
    ] {
        for glc in [false, true] {
            code[1] = op | if glc { 0x4000 } else { 0 };
            let (a, m) = run_live(&code, &abi, &[7, 0]);
            assert_eq!(a[33], 0);
            assert_eq!(m, [expected, if glc { 7 } else { 4 }]);
        }
    }
    code[1] = 0xe0c84000;
    let (a, m) = run_live(&code, &abi, &[7]);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 4, 0, 4]);
    assert_eq!(m, [11]);
    let (a, m) = run_live(&code, &abi, &[7, 0]);
    assert_eq!(a[33], 0);
    assert_eq!(m, [11, 7]);
    abi[2] = 3;
    let (a, m) = run_live(&code, &abi, &[7, 9]);
    assert_eq!(a[33], 0);
    assert_eq!(m, [7, 0]);
    abi[2] = 4;
    abi[0] = 8;
    let (a, m) = run_live(&code, &abi, &[7, 9]);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 8, 0, 4]);
    assert_eq!(m[0], 7);
    abi[0] = 1;
    let (a, _) = run_live(&code, &abi, &[7, 9]);
    assert_eq!(a[33], fault::MISALIGNED);
}
#[test]
fn ps5_live_buffer_atomic_extrema_use_input_denorm_mode() {
    let mut abi = [0; 42];
    abi[..8].copy_from_slice(&[0, 0, 4, 0x31014fac, 4, 0, 4, 0x31014fac]);
    let mut o = Options::compute_wave(8, [1, 1, 1], 0, 0);
    o.wave64 = true;
    o.ieee = false;
    for mode in [0xc0, 0xd0, 0xe0, 0xf0] {
        o.float_mode = mode;
        let tiny = u32::from(mode & 0x10 != 0);
        for (old, src, min, max) in [
            (1, 0x80000001, 0x80000000 | tiny, tiny),
            (0x80000000, 0, 0x80000000, 0),
            (0xff800003, 0x7fc00123, 0xffc00003, 0xffc00003),
            (0x7fc00123, 1, tiny, tiny),
            (0x7fc00123, 0xffc00124, 0xffc00124, 0xffc00124),
        ] {
            abi[7] = src;
            for (op, want) in [(0xe0fc4000, min), (0xe1004000, max)] {
                let code = [
                    0x7e020207, op, 0x80000100, 0xbf8c0000, 0xdc708000, 0x00040100, 0xbbfd0000,
                    0xbf810000,
                ];
                let (a, m) = run_live_with(&code, &abi, &[old, 0], &o);
                assert_eq!(a[33], 0);
                assert_eq!(m, [want, old]);
            }
        }
    }
}
#[test]
fn ps5_live_buffer_atomic_extrema_reject_unverified_modes() {
    let p = Isa::Ps5
        .decode_all(&[0xe0fc4000, 0x80000100, 0xbf810000])
        .unwrap();
    let mut o = Options::compute_wave(8, [1, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc1;
    assert!(
        lower_ps5_live_v1(&p, &o)
            .unwrap_err()
            .to_string()
            .contains("BUFFER_ATOMIC_FMIN")
    );
}
#[test]
fn ps5_live_atomic_pair_checks_both_words_before_access() {
    let mut abi = [0; 42];
    abi[..8].copy_from_slice(&[8, 0, 8, 0x31014fac, 16, 0, 8, 0x31014fac]);
    abi[36] = 4;
    let mem = [77, 3, 5, 9, 10];
    let mut code = [
        0x7e020206, 0x7e040207, 0xe1684000, 0x80000100, 0xbf8c0000, 0xe0740000, 0x80010100,
        0xbbfd0000, 0xbf810000,
    ];
    for (op, want) in [
        (0xe1684000, [77, 11, 0x31014fad, 3, 5]),
        (0xe1400000, [77, 8, 0x31014fac, 8, 0x31014fac]),
    ] {
        code[2] = op;
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], 0);
        assert_eq!(m, want);
    }
    abi[6] = 0;
    let (a, m) = run_live(&code, &abi, &mem[..2]);
    assert_eq!(a[33], fault::OUTSIDE);
    assert_eq!(&a[38..], &[1, 8, 0, 8]);
    assert_eq!(m, mem[..2]);
    abi[2] = 7;
    let (a, m) = run_live(&code, &abi, &mem[..2]);
    assert_eq!(a[33], 0);
    assert_eq!(m, mem[..2]);
    abi[2] = 8;
    abi[0] = 4;
    let (a, m) = run_live(&code, &abi, &mem);
    assert_eq!(a[33], fault::MISALIGNED);
    assert_eq!(m, mem);
    let p = Isa::Ps5.decode_all(&code).unwrap();
    assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [65, 1, 1], 0, 0)).is_err());
    code[3] = 0x8000ff00;
    let p = Isa::Ps5.decode_all(&code).unwrap();
    assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [1, 1, 1], 0, 0)).is_err());
}
#[test]
fn ps5_live_bpermute_without_lds() {
    let code = prog(&[
        vop2(26, 1, int(2), 0),
        vec![vop2(29, 2, 255, 0)[0], 128],
        vec![0xdacc007f, 0x02000201],
        global(28, 0, 1, 2, 0, 0),
    ]);
    for (threads, wave64) in [(32, false), (64, true)] {
        let mut o = Options::compute_wave(8, [threads, 1, 1], 0, 0);
        o.wave64 = wave64;
        let (a, m) = run_live_with(&code, &[0; 42], &[0; 64], &o);
        assert_eq!(a[33], 0);
        for lane in 0..threads {
            assert_eq!(m[lane as usize], 128 + (lane & 32) + ((lane + 31) & 31));
        }
    }
    for op in [0xdace0000, 0xd8d80000, 0xd8340000] {
        let p = Isa::Ps5.decode_all(&prog(&[vec![op, 0x02000201]])).unwrap();
        assert!(lower_ps5_live_v1(&p, &Options::compute_wave(8, [1, 1, 1], 0, 0)).is_err());
    }
}
fn checked_lds(body: &[u32], threads: u32) -> (u32, u32) {
    let mut o = Options::compute_wave(8, [threads, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.workgroup.as_mut().unwrap().lds_blocks = 1;
    let code = [
        &[0x7e020280, 0x7e0402a5, 0x7e0602a6, 0x7e0802a7, 0x7e0a02a8][..],
        body,
        &[0xbf8c0000, 0xdc708000, 0x00000301, 0xbbfd0000, 0xbf810000],
    ]
    .concat();
    let p = Isa::Ps5.decode_all(&code).unwrap();
    let spv = lower_ps5_live_v1(&p, &o).unwrap();
    spirv_val(&spv);
    let mut env = env();
    env.uniforms.insert((0, 0), 0x10000);
    env.uniforms.insert((0, 1), 0x100000);
    let mut result = relift_gpu_spvi::group::run_workgroup(
        &spv,
        &env,
        &Memory { regions: vec![] },
        Memory {
            regions: vec![(0x10000, vec![0; 168]), (0x100000, vec![0; 4])],
        },
        [1, 1, 1],
        1,
        1000000,
    )
    .unwrap();
    (
        result.mem.read(0x10000 + 132, 4) as u32,
        result.mem.read(0x100000, 4) as u32,
    )
}
#[test]
fn ps5_live_lds_checks_before_reading_and_rejects_conflicting_stores() {
    let w = [0xd8340000, 0x201, 0xbf8c0000];
    let r = [0xd8d80000, 0x03000001];
    let wr = [&w[..], &r].concat();
    assert_eq!(checked_lds(&wr, 1), (0, 37));
    assert_eq!(checked_lds(&[&w[..], &wr].concat(), 1), (0, 37));
    assert_eq!(checked_lds(&r, 1).0, 1 << 20);
    assert_eq!(
        checked_lds(&[&w[..], &[0xd8d80004, 0x03000001]].concat(), 1).0,
        1 << 20
    );
    assert_eq!(checked_lds(&wr, 2).0, 1 << 21);
    assert_eq!(checked_lds(&[0xd8d80200, 0x03000001], 1).0, 1 << 22);
    assert_eq!(
        checked_lds(&[0xd8d80001, 0x03000001], 1).0,
        fault::MISALIGNED
    );
}
#[test]
fn ps5_live_lds_atomics_require_an_initialized_word() {
    for (op, expected) in [
        (0xd8000000, 42),
        (0xd8200000, 37),
        (0xd8240000, 5),
        (0xd8480000, 0),
        (0xd84c0000, 0),
    ] {
        let body = [
            0xd8340000, 0x201, 0xbf8c0000, 0x7e040285, op, 0x201, 0xbf8c0000, 0xd8d80000,
            0x03000001,
        ];
        assert_eq!(checked_lds(&body, 1), (0, expected));
        assert_eq!(checked_lds(&body[4..6], 1).0, fault::LDS_UNINITIALIZED);
    }
    assert_eq!(
        checked_lds(&[0xd8340000, 0x201, 0xbf8c0000, 0xd8800000, 0x03000201], 1),
        (0, 37)
    );
    assert_eq!(checked_lds(&[0xd8000200, 0x201], 1).0, fault::LDS_BOUNDS);
}

#[test]
fn ps5_live_lds_checks_each_word_of_wide_and_paired_accesses() {
    for (w, r, src) in [
        (0xd9340000, 0xd9d80000, 0x201),
        (0xdb780000, 0xdbf80000, 0x201),
        (0xdb7c0000, 0xdbfc0000, 0x201),
        (0xd8380100, 0xd8dc0100, 0x40201),
        (0xd83c0100, 0xd8e00100, 0x40201),
        (0xd9380100, 0xd9dc0100, 0x40201),
    ] {
        assert_eq!(
            checked_lds(&[w, src, 0xbf8c0000, r, 0x03000001], 1),
            (0, 37)
        );
        assert_eq!(
            checked_lds(&[0xd8340000, 0x201, 0xbf8c0000, r, 0x03000001], 1).0,
            1 << 20
        );
    }
    assert_eq!(checked_lds(&[0xdb7c01f4, 0x201], 1).0, 1 << 22);
    assert_eq!(
        checked_lds(
            &[
                0xbefc0380, 0xdac00000, 0x200, 0xbf8c0000, 0xdac40000, 0x03000000
            ],
            1
        ),
        (0, 37)
    );
}
#[test]
fn ps5_live_global_load_checks_vector_destinations_and_the_full_span() {
    for (op, n) in [(0xdc348000, 2), (0xdc3c8000, 3), (0xdc388000, 4)] {
        let mut code = vec![0x7e020280, op, 0x02000001, 0xbf8c0000];
        for j in 0..n {
            code.extend([0xdc708010 + 4 * j, 0x201 + 256 * j]);
        }
        code.extend([0xbbfd0000, 0xbf810000]);
        let mut abi = [0; 42];
        abi[0] = 0xffff_fff8;
        abi[1] = 1;
        abi[36] = abi[0];
        abi[37] = 1;
        let mem = [37, 39, 41, 43, 0, 0, 0, 0];
        let (a, m) = run_live(&code, &abi, &mem);
        assert_eq!(a[33], 0);
        assert_eq!(&m[4..4 + n as usize], &mem[..n as usize]);
        let (a, _) = run_live(&code, &abi, &mem[..n as usize - 1]);
        assert_eq!(a[33], fault::OUTSIDE);
        assert_eq!(&a[38..], &[1, abi[0], 1, 4 * n]);
        abi[0] += 2;
        let (a, _) = run_live(&code, &abi, &mem);
        assert_ne!(a[33] & fault::MISALIGNED, 0);
        let mut o = Options::compute_wave(8, [1, 1, 1], 0, 0);
        o.wave64 = true;
        for invalid in [0xff000001, 0x027d00ff] {
            code[2] = invalid;
            let p = Isa::Ps5.decode_all(&code).unwrap();
            assert!(lower_ps5_live_v1(&p, &o).is_err());
        }
    }
}
