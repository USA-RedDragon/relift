use relift_gpu_amdgpu::lower::{NggMaskInput, ngg_wave64_masks};

const END: u32 = 0xbf810000;
const FIRST: u32 = 0x7e140502;
const FULL: u32 = 0xbefe04c1;

fn region(words: &[u32]) -> NggMaskInput<'static> {
    NggMaskInput {
        wave_index: 0,
        wave_count: 1,
        start: 0,
        end: words.len() - 1,
        exec: u64::MAX,
        scc: None,
        vectors: &[],
        scalars: &[],
        broadcast: None,
    }
}

#[test]
fn vccz_observes_lane_63_after_cmpx() {
    let words = [0x7d840f02, 0x7da80e81, 0xbf860001, 0xbe900387, END];
    let mut rhs = [0; 64];
    rhs[63] = 1;
    let vectors = [(2, [1; 64]), (7, rhs)];
    let input = NggMaskInput {
        vectors: &vectors,
        ..region(&words)
    };
    let proof = ngg_wave64_masks(&words, input).unwrap();
    assert_eq!(proof.vcc(), Some(1 << 63));
    assert_eq!(proof.exec(), (1 << 63) - 1);
    assert_eq!(proof.scalar(16), Some(7), "VCCZ lost the high half");
    assert_eq!(proof.path(), &[0, 1, 2, 3, 4]);
    let reduced = NggMaskInput { exec: 1, ..input };
    let proof = ngg_wave64_masks(&words, reduced).unwrap();
    assert_eq!(proof.vcc(), Some(0));
    assert_eq!(proof.scalar(16), None);
    assert_eq!(proof.path(), &[0, 1, 2, 4]);
}

#[test]
fn first_lane_is_selected_by_the_entire_exec_pair() {
    let words = [FIRST, END];
    let vectors = [(2, std::array::from_fn(|k| 1000 + k as u32))];
    for (exec, value) in [(0x84, 1002), (1 << 63, 1063), (9 << 33, 1033)] {
        let input = NggMaskInput {
            exec,
            vectors: &vectors,
            ..region(&words)
        };
        let proof = ngg_wave64_masks(&words, input).unwrap();
        assert_eq!(proof.scalar(10), Some(value));
        assert_eq!(proof.exec(), exec);
    }
    let input = NggMaskInput {
        exec: 0,
        vectors: &vectors,
        ..region(&words)
    };
    assert_eq!(
        ngg_wave64_masks(&words, input).err(),
        Some("NGG empty first lane")
    );
}

#[test]
fn symbolic_broadcast_reaches_only_the_three_export_lanes() {
    for (wave_index, wave_count, select) in [(0, 1, 0xbefe0484), (1, 2, 0xbefe0481)] {
        let words = [
            0xbf840007, select, 0x7e180517, FULL, 0xd7650002, 0x000106c1, 0x7da80486, 0x7e16020c,
            END,
        ];
        let input = NggMaskInput {
            wave_index,
            wave_count,
            start: 1,
            broadcast: Some(23),
            ..region(&words)
        };
        let proof = ngg_wave64_masks(&words, input).unwrap();
        assert_eq!(proof.exec(), 7);
        assert!(proof.scalar_is_broadcast(12));
        assert_eq!(proof.scalar(12), None);
        for lane in 0..64 {
            assert_eq!(proof.vector_is_broadcast(11, lane), lane < 3);
            assert_eq!(proof.vector(2, lane), Some(3 + u32::from(lane.min(32))));
        }
    }
}

#[test]
fn refuses_other_entries_escapes_and_unproved_values() {
    for (words, start, end) in [
        (&[0xbf840001, FULL, FIRST, END][..], 1, 3),
        (&[0xbf840002, FULL, FIRST, END], 0, 2),
        (&[0xbf88ffff, END], 0, 1),
        (&[0xbf860001, FULL, END], 0, 2),
        (&[0xbf840001, FULL, END], 0, 2),
        (&[0xbf8a0000, END], 0, 1),
        (&[0x7ed40502, END], 0, 1),
        (&[0x7e140503, END], 0, 1),
        (&[0xd7650002, 0x000106c1, END], 1, 2),
        (&[0xd7650002, 0x000106c1, END], 0, 1),
        (&[FULL, END], 0, 0),
        (&[FULL, END], 0, 3),
    ] {
        let input = NggMaskInput {
            start,
            end,
            broadcast: Some(2),
            ..region(words)
        };
        assert!(ngg_wave64_masks(words, input).is_err(), "{words:x?}");
    }
    let words = [FIRST, END];
    for (wave_index, wave_count) in [(0, 0), (1, 1), (2, 2)] {
        let input = NggMaskInput {
            wave_index,
            wave_count,
            broadcast: Some(2),
            ..region(&words)
        };
        assert!(ngg_wave64_masks(&words, input).is_err());
    }
    let input = NggMaskInput {
        broadcast: Some(2),
        vectors: &[(2, [0; 64])],
        ..region(&words)
    };
    assert!(ngg_wave64_masks(&words, input).is_err());
}

#[test]
fn saved_pair_and_scalar_votes_survive_a_forward_join() {
    let words = [
        0xbe902408, 0xbf880002, 0xbf0d9f11, 0xbf840001, 0xbe92038b, 0xbefe0410, END,
    ];
    for (exec, hi, written) in [
        (1u64 << 63, 1 << 31, true),
        (1, 0, true),
        (1 << 32, 1, false),
    ] {
        let scalars = [(8, 0), (9, hi)];
        let input = NggMaskInput {
            exec,
            scalars: &scalars,
            ..region(&words)
        };
        let proof = ngg_wave64_masks(&words, input).unwrap();
        assert_eq!(proof.exec(), exec);
        assert_eq!(proof.scalar(16), Some(exec as u32));
        assert_eq!(proof.scalar(17), Some((exec >> 32) as u32));
        assert_eq!(proof.scalar(18), written.then_some(11));
    }
}

#[test]
fn mbcnt_uses_each_half_and_cmpx_is_signed() {
    let words = [
        0xd7650002, 0x000100c1, 0xd7660002, 0x000204c1, 0x7d280507, END,
    ];
    let mut values = [0; 64];
    values[0] = u32::MAX;
    values[31] = 32;
    values[63] = 64;
    let input = NggMaskInput {
        vectors: &[(7, values)],
        ..region(&words)
    };
    let proof = ngg_wave64_masks(&words, input).unwrap();
    assert_eq!(proof.exec(), (1 << 31) | (1 << 63));
    for lane in 0..64 {
        assert_eq!(proof.vector(2, lane), Some(u32::from(lane)));
    }
}

#[test]
fn inverted_save_and_jump_select_only_the_issued_definition() {
    let words = [
        0xbe903708, 0xbf850002, 0xbe910381, 0xbf820001, 0xbe910382, END,
    ];
    for (low, expected, path) in [(1, 1, [0, 1, 2, 3, 5].as_slice()), (0, 2, &[0, 1, 4, 5])] {
        let input = NggMaskInput {
            scalars: &[(8, low), (9, 0)],
            exec: 1,
            ..region(&words)
        };
        let proof = ngg_wave64_masks(&words, input).unwrap();
        assert_eq!(proof.exec(), u64::from(1 - low));
        assert_eq!(proof.scc(), Some(low == 0));
        assert_eq!(proof.scalar(17), Some(expected));
        assert_eq!(proof.path(), path);
    }
}

#[test]
fn integer_predicates_cover_less_equal_greater_and_exclude_inactive_lanes() {
    let mut rhs = [0; 64];
    rhs[..3].copy_from_slice(&[2, 1, 0]);
    let vectors = [(2, [1; 64]), (7, rhs)];
    for (cmp, expected) in [
        (0x7d820f02, 1),
        (0x7d840f02, 2),
        (0x7d860f02, 3),
        (0x7d880f02, 4),
        (0x7d8a0f02, 5),
        (0x7d8c0f02, 6),
    ] {
        let words = [cmp, END];
        let input = NggMaskInput {
            exec: 7,
            vectors: &vectors,
            ..region(&words)
        };
        let proof = ngg_wave64_masks(&words, input).unwrap();
        assert_eq!(proof.vcc(), Some(expected));
        assert_eq!(proof.exec(), 7);
    }
}

#[test]
fn explicit_pair_predicate_rejects_modifiers_and_opaque_input() {
    let vectors = [(2, [5; 64])];
    let scalars = [(4, 5)];
    for (op, valid) in [(0xd4c2000a, true), (0xd4c2010a, false), (0xd4c2000b, false)] {
        let words = [op, 0x00000902, END];
        let input = NggMaskInput {
            exec: 1 << 47,
            vectors: &vectors,
            scalars: &scalars,
            ..region(&words)
        };
        let proof = ngg_wave64_masks(&words, input);
        if valid {
            let proof = proof.unwrap();
            assert_eq!(proof.scalar(10), Some(0));
            assert_eq!(proof.scalar(11), Some(1 << 15));
            assert_eq!(proof.vcc(), None);
        } else {
            assert!(proof.is_err());
        }
        let opaque = NggMaskInput {
            vectors: &[],
            broadcast: Some(2),
            ..input
        };
        assert!(ngg_wave64_masks(&words, opaque).is_err());
    }
}
