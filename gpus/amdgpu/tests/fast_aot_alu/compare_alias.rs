use super::{ACTIVE, OUT, STRIDE, check, fixture, options};

const fn cmp(op: u32, a: u32, b: u32) -> u32 {
    0x7c00_0000 | op << 17 | b << 9 | a
}

#[test]
fn old_scalar_in_both_passes() {
    for (name, words, high, pair, mask) in [
        ("ge", vec![cmp(6, 106, 5)], false, false, [0x8000_0004, 8]),
        ("gt", vec![cmp(4, 107, 5)], true, false, [4, 8]),
        ("gtlo", vec![cmp(4, 106, 5)], false, false, [4, 8]),
        (
            "pairlo",
            vec![cmp(4, 249, 5), 0x0686_8808],
            false,
            true,
            [4, 8],
        ),
        (
            "pair",
            vec![cmp(4, 249, 5), 0x0686_8809],
            true,
            true,
            [4, 8],
        ),
    ] {
        let mut program = words;
        let source = if pair { 8 } else { 106 };
        program.extend([0xbe8a_0300 | source, 0xbe8b_0300 | (source + 1)]);
        for waves in [1, 2] {
            let code = options().fast_alu_audit(&program, waves).unwrap();
            let (mut abi, mut want) = fixture(waves, 23);
            for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
                let dst = &mut want[16 + n * OUT..][..OUT];
                let scalar = if n == 0 { 1.0_f32 } else { -1.0 };
                let slot = if pair { 24 } else { 6 };
                w[slot + usize::from(high)] = scalar.to_bits();
                for (lane, value) in
                    ACTIVE
                        .into_iter()
                        .zip([scalar - 1.0, scalar, scalar - 1.0, scalar + 1.0])
                {
                    w[34 + 5 * 66 + lane] = value.to_bits();
                    dst[16 + 5 * 64 + lane] = value.to_bits();
                }
                let out = if pair { 1 } else { 9 };
                dst[out..out + 2].copy_from_slice(&mask);
                dst[3..5].copy_from_slice(&mask);
            }
            check(&format!("alias-{name}-{waves}"), &code, &abi, &want);
        }
    }
}

#[test]
fn scalar_pairs_and_subwords() {
    let active = [0x8000_0004, 0x8000_0008];
    for (name, words, seed, first, second) in [
        (
            "ne",
            [cmp(197, 249, 106), 0x8686_0080],
            [1, 0],
            active,
            [0; 2],
        ),
        (
            "half",
            [cmp(206, 249, 128), 0x8686_006a],
            [0x3c00, 0xbc00],
            active,
            [0; 2],
        ),
        ("wide", [0xd4e5_006a, 106 | 8 << 9], [0, 1], [0; 2], active),
        (
            "gtzero",
            [cmp(4, 249, 128), 0x8686_006a],
            [0x3f80_0000, 0],
            active,
            [0; 2],
        ),
        (
            "gezero",
            [cmp(6, 249, 128), 0x8686_006a],
            [0, 0xbf80_0000],
            active,
            [0; 2],
        ),
        (
            "both",
            [cmp(6, 249, 107), 0x8686_006a],
            [0x4000_0000, 0xbf80_0000],
            active,
            [0; 2],
        ),
    ] {
        let code = options().fast_alu_audit(&words, 2).unwrap();
        let (mut abi, mut want) = fixture(2, 17);
        for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            w[6] = seed[n];
            w[7] = 0;
            let dst = &mut want[16 + n * OUT..][..OUT];
            dst[9..11].copy_from_slice(&[first, second][n]);
        }
        check(&format!("alias-{name}"), &code, &abi, &want);
    }
}

#[test]
fn nlt_zero_snapshots_both_passes() {
    let words = [cmp(14, 249, 128), 0x8686_006a, 0xbe8a_036a, 0xbe8b_036b];
    for waves in [1, 2] {
        let code = options().fast_alu_audit(&words, waves).unwrap();
        let (mut abi, mut want) = fixture(waves, 29);
        for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            w[6] = [0xbf80_0000, 0x7fc0_1234][n];
            let dst = &mut want[16 + n * OUT..][..OUT];
            let mask = if n == 0 { [0, 0] } else { [w[3], w[4]] };
            dst[9..11].copy_from_slice(&mask);
            dst[3..5].copy_from_slice(&mask);
        }
        check(&format!("nlt-zero-{waves}"), &code, &abi, &want);
    }
}

#[test]
fn selected_integer_masks() {
    for (sel, shift) in [0_u32, 8, 16, 24, 0, 16].into_iter().enumerate() {
        let sel = sel as u32;
        let (value, mask): (u32, u32) = if sel < 4 {
            (0xa5, 255)
        } else {
            (0x8195, 65535)
        };
        for (name, words, slot, out) in [
            ("vcc", [cmp(197, 249, 5), 0x0086_006a | sel << 24], 6, 9),
            ("pair", [cmp(197, 249, 8), 0x8600_8805 | sel << 16], 24, 1),
        ] {
            for waves in [1, 2] {
                let code = options().fast_alu_audit(&words, waves).unwrap();
                let (mut abi, mut want) = fixture(waves, 31);
                for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
                    w[slot] = value + n as u32;
                    let dst = &mut want[16 + n * OUT..][..OUT];
                    for (lane, field) in
                        ACTIVE.into_iter().zip([value, value + 1, value, value + 1])
                    {
                        let bits = !(mask << shift) | field << shift;
                        w[34 + 5 * 66 + lane] = bits;
                        dst[16 + 5 * 64 + lane] = bits;
                    }
                    let result = [[0x8000_0000; 2], [4, 8]][n];
                    dst[out..out + 2].copy_from_slice(&result);
                }
                check(
                    &format!("selected-{name}-{sel}-{waves}"),
                    &code,
                    &abi,
                    &want,
                );
            }
        }
    }
}

#[test]
fn ordered_sources_and_inline_floats() {
    let active = [0x8000_0004, 0x8000_0008];
    for (name, words, masks) in [
        ("left", [cmp(14, 249, 106), 0x8686_0080], [active, [0; 2]]),
        ("float", [cmp(14, 249, 242), 0x8686_006a], [[0; 2], active]),
        ("scalar", [cmp(14, 249, 106), 0x8686_0008], [active, [0; 2]]),
        ("vector", [cmp(14, 249, 5), 0x0686_006a], [[4, 0], active]),
    ] {
        let code = options().fast_alu_audit(&words, 2).unwrap();
        let (mut abi, mut want) = fixture(2, 37);
        for (n, w) in abi[48..].as_chunks_mut::<STRIDE>().0.iter_mut().enumerate() {
            w[6] = [0xbf80_0000, 0x3f80_0000][n];
            w[24] = 0;
            let dst = &mut want[16 + n * OUT..][..OUT];
            dst[9..11].copy_from_slice(&masks[n]);
        }
        check(&format!("nlt-{name}"), &code, &abi, &want);
    }
}

#[test]
fn refuses_without_reread_evidence() {
    for (lo, field) in [(106, 0), (8, 0x8800)] {
        for words in [
            [cmp(12, 249, 128), 0x8686_0000 | field | lo],
            [cmp(13, 249, 128), 0x8686_0000 | field | lo],
            [cmp(9, 249, lo), 0x8686_0080 | field],
            [cmp(14, 249, 128), 0x8686_0000 | field | (lo + 1)],
            [cmp(197, 249, 5), 0x0386_0000 | field | (lo + 1)],
            [cmp(197, 249, lo + 1), 0x8605_0005 | field],
        ] {
            let err = options().fast_alu_audit(&words, 1).unwrap_err();
            assert!(
                err.to_string().contains("wave64 overlap"),
                "{words:x?}: {err}"
            );
        }
    }
}

#[test]
fn refuses_unmeasured_neighbors() {
    for words in [
        vec![cmp(2, 107, 5)],
        vec![cmp(129, 106, 5)],
        vec![cmp(197, 249, 5), 0x0386_ea6a],
        vec![cmp(197, 249, 5), 0x0b86_006a],
        vec![cmp(197, 249, 5), 0x0385_006a],
        vec![cmp(133, 249, 5), 0x0386_006a],
        vec![cmp(14, 249, 129), 0x8686_006a],
        vec![cmp(14, 249, 128), 0x8686_ea6a],
        vec![cmp(14, 249, 128), 0x8696_006a],
        vec![cmp(14, 249, 106), 0x8686_8808],
        vec![cmp(6, 249, 5), 0x0686_8809],
        vec![cmp(4, 249, 5), 0x0686_ea6a],
        vec![cmp(4, 249, 5), 0x0696_8808],
        vec![cmp(4, 249, 5), 0x0685_8808],
        vec![cmp(4, 249, 5), 0x068e_8808],
        vec![cmp(4, 249, 129), 0x8686_006a],
        vec![cmp(4, 249, 128), 0x8686_016a],
        vec![cmp(237, 249, 106), 0x8686_00f2],
        vec![0xd4e5_006a, 106 | 106 << 9],
        vec![0xd4e5_0008, 8 | 10 << 9],
        vec![0xd406_006a, 106 | 261 << 9],
    ] {
        let err = options().fast_alu_audit(&words, 1).unwrap_err();
        assert!(
            err.to_string().contains("wave64 overlap"),
            "{words:x?}: {err}"
        );
    }
}
