use super::common::*;
use relift_gpu_amdgpu::{Decode, Isa, lower::Lower};
use relift_gpu_spvi::Module;

fn sdwa(words: [u32; 2], wave: &Wave) -> Wave {
    let p = Isa::Ps5.decode_all(&prog(&[words.to_vec()])).unwrap();
    let spv = Isa::Ps5.lower(&p, &options()).unwrap();
    spirv_val(&spv);
    run_module(&Module::parse(&spv), wave)
}

#[test]
fn add_nc_clamps_unsigned_overflow() {
    let mut w = Wave::new();
    w.splat(2, u32::MAX - 2);
    w.v[7] = std::array::from_fn(|i| i as u32);
    w.s[VCC_LO as usize] = 0x5555;
    for words in [[0xd525800a, 0x02020f02], [0x4a140ef9, 0x06062602]] {
        let r = sdwa(words, &w);
        assert_eq!(r.s[VCC_LO as usize], 0x5555);
        for l in 0..32 {
            assert_eq!(r.v[10][l], w.v[2][l].saturating_add(w.v[7][l]));
        }
    }
}

#[test]
fn sdwa_subwords_and_masks() {
    let mut w = Wave::new();
    w.splat(1, 0x81828384);
    w.splat(10, 0x11223344);
    assert_eq!(sdwa([0x7e1402f9, 0x00041501], &w).v[10][0], 0x83843344);
    assert_eq!(sdwa([0x7e1402f9, 0x000a0901], &w).v[10][0], 0xffff8200);
    for (sel, v) in [0x81, 0x82, 0x83, 0x84]
        .into_iter()
        .rev()
        .chain([0x8384, 0x8182, 0x81828384])
        .enumerate()
    {
        assert_eq!(
            sdwa([0x7e1402f9, 0x601 | (sel as u32) << 16], &w).v[10][0],
            v
        );
    }
    w.s[3] = 0x4567;
    assert_eq!(sdwa([0x7e1402f9, 0x00800603], &w).v[10][0], 0x67);
    assert_eq!(sdwa([0x7e1402f9, 0x000a0601], &w).v[10][0], 0xffffff82);
    for (sel, expected) in [
        0x84, 0x8400, 0x840000, 0x84000000, 0x8384, 0x83840000, 0x81828384,
    ]
    .into_iter()
    .enumerate()
    {
        assert_eq!(
            sdwa([0x7e1402f9, 0x00060001 | (sel as u32) << 8], &w).v[10][0],
            expected
        );
    }
    w.splat(7, 0x8400);
    w.v[7][5] = 0;
    w.s[VCC_LO as usize] = 0x1234;
    let r = sdwa([0x7d840ef9, 0x01008401], &w);
    assert_eq!(r.s[4], !(1u32 << 5));
    assert_eq!(r.s[VCC_LO as usize], 0x1234);
    assert_eq!(
        sdwa([0x7da40ef9, 0x01000001], &w).s[EXEC_LO as usize],
        !(1u32 << 5)
    );
    w.splat(1, (-2f32).to_bits());
    w.splat(7, 1f32.to_bits());
    assert_eq!(
        sdwa([0x08140ef9, 0x06360601], &w).v[10][0],
        (-3f32).to_bits()
    );
    for hi in [0x00070601, 0x00060701, 0x00061e01] {
        let p = Isa::Ps5.decode_all(&prog(&[vec![0x7e1402f9, hi]])).unwrap();
        assert!(Isa::Ps5.lower(&p, &options()).is_err());
    }
}
