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
fn refuses_unmeasured_neighbors() {
    for words in [
        vec![cmp(2, 107, 5)],
        vec![cmp(129, 106, 5)],
        vec![cmp(197, 249, 5), 0x0386_006a],
        vec![cmp(14, 249, 128), 0x8686_006a],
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
