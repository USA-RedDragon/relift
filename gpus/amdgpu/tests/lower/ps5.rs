use super::common::*;
use relift_gpu_spvi::Module;

#[test]
fn ps5_mad_rounds_twice_and_flushes() {
    let mut wave = Wave::new();
    wave.splat(1, 0xbf800000);
    wave.splat(2, 0x3f800001);
    wave.splat(3, 0x3f7ffffe);
    wave.splat(4, 0xbf800000);
    for (words, expected) in [
        (vec![0x3e020702], 0),
        (vec![0xd5410001, 0x04120702], 0),
        (vec![0x42020702, 0xbf800000], 0),
        (vec![0x40020702, 0x3f7ffffe], 0x3fffffff),
    ] {
        let p = Isa::Ps5.decode_all(&prog(&[words])).unwrap();
        let spv = Isa::Ps5.lower(&p, &options()).unwrap();
        spirv_val(&spv);
        assert_eq!(run_module(&Module::parse(&spv), &wave).v[1], [expected; 32]);
    }
    let p = Isa::Ps5
        .decode_all(&prog(&[vec![0xd5410001, 0x04120702]]))
        .unwrap();
    for mode in [0, 0x30] {
        let mut o = options();
        o.float_mode = mode;
        let spv = Isa::Ps5.lower(&p, &o).unwrap();
        spirv_val(&spv);
        for (a, b, c, expected) in [
            (1, 0x7e800000, 0, 0),
            (0x00800000, 0x3f000000, 0x00800000, 0x00800000),
            (0x00800001, 0x3f800000, 0x80800000, 0),
            (0x80800001, 0x3f800000, 0x00800000, 0x80000000),
        ] {
            wave.splat(2, a);
            wave.splat(3, b);
            wave.splat(4, c);
            assert_eq!(run_module(&Module::parse(&spv), &wave).v[1], [expected; 32]);
        }
    }
}

use relift_gpu_amdgpu::lower::Lower;
use relift_gpu_amdgpu::{Decode, Isa};

#[test]
fn ps5_refusal_names_the_target() {
    let mut o = options();
    o.wave64 = true;
    let err = Isa::Ps5.lower(&[], &o).unwrap_err();
    assert!(err.to_string().contains("ps5: only wave32"), "{err}");
}

#[test]
fn ps5_distinguishes_unfused_alu() {
    let isa = Isa::Ps5;
    for (words, name) in [
        (vec![0x3e020702], "V_MAC_F32"),
        (vec![0xd51f0001, 0x02020702], "V_MAC_F32"),
        (vec![0xd5410001, 0x04120702], "V_MAD_F32"),
        (vec![0x40020702, 0x40400000], "V_MADMK_F32"),
        (vec![0x42020702, 0x40400000], "V_MADAK_F32"),
    ] {
        let i = isa.decode(&words).expect(name);
        assert_eq!(i.name(), name);
        assert_eq!(i.words(), words.len());
        assert!(Isa::Gfx10_3.decode(&words).is_err());
    }
    for (words, name) in [
        (vec![0x0c140f02], "V_MAC_LEGACY_F32"),
        (vec![0xd506000a, 0x00000902], "V_MAC_LEGACY_F32"),
        (vec![0xd5400001, 0x04120702], "V_MAD_LEGACY_F32"),
    ] {
        let p = isa.decode_all(&prog(&[words])).unwrap();
        assert_eq!(p[0].name(), name);
        assert!(
            isa.lower(&p, &options())
                .unwrap_err()
                .to_string()
                .contains(name)
        );
    }
}
