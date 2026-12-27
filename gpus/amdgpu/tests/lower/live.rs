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
    let p = Isa::Ps5.decode_all(code).unwrap();
    let mut o = Options::compute_wave(7, [1, 1, 1], 0, 0);
    o.wave64 = true;
    let spv = lower_ps5_live_v1(&p, &o).unwrap();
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
    for bit in [24, 23, 28, 30] {
        abi[3] = 0x31014fac ^ (1 << bit);
        let (a, m) = run_live(COPY, &abi, &[5, 2, 9]);
        assert_eq!(a[33], fault::RESOURCE);
        assert_eq!(&a[38..], &[0; 4]);
        assert_eq!(m, [5, 5, 9]);
    }
    abi[3] = 0x31014004;
    abi[1] = 1 << 16;
    let (a, _) = run_live(COPY, &abi, &[5, 2, 9]);
    assert_eq!(a[33], fault::RESOURCE);
}
#[test]
fn ps5_live_rejects_unsupported_address_modes() {
    let o = Options::compute_wave(7, [1, 1, 1], 0, 0);
    for (index, mask) in [(4, 1 << 12), (4, 1 << 13), (5, 1 << 24), (1, 1 << 20)] {
        let mut code = COPY.to_vec();
        code[index] ^= mask;
        let p = Isa::Ps5.decode_all(&code).unwrap();
        assert!(lower_ps5_live_v1(&p, &o).is_err(), "{index} {mask}");
    }
    let p = Isa::Ps5.decode_all(COPY).unwrap();
    assert!(lower_ps5_live_v1(&p, &Options::compute_wave(7, [33, 1, 1], 0, 0)).is_err());
}
