use relift_gpu_amdgpu::{
    Isa,
    cfg::{
        Graph, WaveSize,
        progress::{Bound, prove},
    },
};

fn graph(words: &[u32]) -> Graph {
    Graph::decode(Isa::Ps5, words).unwrap()
}

fn rejected(words: &[u32]) {
    assert_eq!(
        prove(&graph(words), WaveSize::Wave32)
            .unwrap_err()
            .to_string(),
        "loop progress unproved"
    );
}

#[test]
fn exec_exit_with_scalar_gate() {
    let mut words = [
        0xbe88_03c4,
        0xbf0a_0608,
        0x3606_0cfd,
        0x7daa_0680,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fffa,
        0xbf81_0000,
    ];
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        for (start, visits) in [(0xc4, 4), (0xc1, 1), (0x80, 1u64 << 32)] {
            words[0] = 0xbe88_0300 | start;
            assert_eq!(
                prove(&graph(&words), wave).unwrap()[&1],
                Bound::Constant(visits)
            );
        }
    }
    for (k, bad) in [
        (1, 0xbf0a_0806),
        (1, 0xbf0b_0608),
        (2, 0x3606_0c81),
        (2, 0x3806_0cfd),
        (3, 0x7daa_0681),
        (3, 0x7daa_0880),
        (4, 0xbf89_0002),
        (5, 0x8108_8208),
        (5, 0xbe88_0380),
    ] {
        let mut changed = words;
        changed[k] = bad;
        rejected(&changed);
    }
}

#[test]
fn scalar_gate_cannot_be_bypassed_or_overwritten() {
    let mut words = vec![
        0xbe88_0380,
        0xbf0a_0608,
        0x3606_0cfd,
        0x7daa_0680,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fff9,
        0xbf81_0000,
    ];
    for (index, extra) in [
        (1, 0xbf85_0001),
        (1, 0xbf85_0002),
        (2, 0xbf0a_8180),
        (3, 0x7e06_0281),
        (3, 0xbefe_03c1),
        (4, 0xbefe_03c1),
        (6, 0x8108_8108),
    ] {
        words.insert(index, extra);
        rejected(&words);
        words.remove(index);
    }
}

#[test]
fn explicit_carry_respects_wave_width_and_counter() {
    let mut words = [
        0xbe88_03c4,
        0xd528_140a,
        0x0018_0902,
        0xbf0a_0608,
        0x3606_0cfd,
        0x7daa_0680,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fff8,
        0xbf81_0000,
    ];
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        assert_eq!(prove(&graph(&words), wave).unwrap()[&1], Bound::Constant(4));
    }
    words[1] = 0xd528_150a;
    let g = graph(&words);
    assert_eq!(prove(&g, WaveSize::Wave32).unwrap()[&1], Bound::Constant(4));
    assert!(prove(&g, WaveSize::Wave64).is_err());
    words[1] = 0xd528_080a;
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        assert!(prove(&graph(&words), wave).is_err());
    }
}

#[test]
fn sdwa_carry_preserves_the_counter_only_when_disjoint() {
    let mut words = [
        0xbe88_03c4,
        0x5014_0ef9,
        0x0606_0801,
        0xbf0a_0608,
        0x3606_0cfd,
        0x7daa_0680,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fff8,
        0xbf81_0000,
    ];
    for (control, narrow, wide) in [
        (0x0606_0801, true, true),
        (0x0606_8801, false, false),
        (0x0606_9501, true, false),
        (0x0606_9401, true, true),
        (0x0606_fd01, false, false),
    ] {
        words[2] = control;
        let g = graph(&words);
        assert_eq!(prove(&g, WaveSize::Wave32).is_ok(), narrow);
        assert_eq!(prove(&g, WaveSize::Wave64).is_ok(), wide);
    }
    for carry in [
        &[0x5014_0f02][..],
        &[0x5014_0eff, 0x1234_5678],
        &[0x5014_0ee9, 0xfac6_8801],
        &[0x5014_0efa, 0xff00_e401],
    ] {
        let mut plain = words.to_vec();
        if carry.len() == 1 {
            plain[8] = 0xbf82_fff9;
        }
        plain.splice(1..3, carry.iter().copied());
        let g = graph(&plain);
        assert_eq!(g.nodes[1].inst.name(), "V_ADD_CO_CI_U32");
        for wave in [WaveSize::Wave32, WaveSize::Wave64] {
            assert_eq!(prove(&g, wave).unwrap()[&1], Bound::Constant(4));
        }
    }
}

#[test]
fn sdwa_select_preserves_scalar_gate() {
    let mut words = [
        0xbe88_03c4,
        0x7c08_0ef9,
        0x0606_eb01,
        0xbf0a_0608,
        0x0206_0ef9,
        0x0606_0601,
        0x3606_06fd,
        0x7daa_0680,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fff6,
        0xbf81_0000,
    ];
    let g = graph(&words);
    assert_eq!(g.nodes[1].inst.field("SDST"), Some(107));
    assert_eq!(g.nodes[3].inst.name(), "V_CNDMASK_B32");
    assert_eq!(prove(&g, WaveSize::Wave32).unwrap()[&1], Bound::Constant(4));
    assert!(prove(&g, WaveSize::Wave64).is_err());
    words[2] = 0x0606_8801;
    rejected(&words);
    words[2] = 0x0606_8a01;
    assert_eq!(
        prove(&graph(&words), WaveSize::Wave64).unwrap()[&1],
        Bound::Constant(4)
    );
}

#[test]
fn mixed_exit_checks_the_current_counter_before_the_backedge() {
    let mut code = [
        0xbe86_0383,
        0x7e00_0206,
        0xbf06_8106,
        0xbf85_0002,
        0x8086_8106,
        0xbf89_fffb,
        0xbf81_0000,
    ];
    for latch in [0xbf89_fffb, 0xbf82_fffb] {
        code[5] = latch;
        assert_eq!(
            prove(&graph(&code), WaveSize::Wave64).unwrap()[&1],
            Bound::Constant(3)
        );
    }
    for (at, word) in [
        (1, 0xbf86_0002),
        (2, 0xbf06_8107),
        (3, 0xbf84_0002),
        (4, 0x8086_8306),
        (4, 0x8086_8006),
        (4, 0xbe86_0383),
    ] {
        let mut broken = code;
        broken[at] = word;
        assert_eq!(
            prove(&graph(&broken), WaveSize::Wave64),
            Err("loop progress unproved")
        );
    }
}

#[test]
fn exec_and_vcc_can_only_survive_a_bounded_scalar_guard() {
    for (wave, select, narrow, latch) in [
        (WaveSize::Wave32, 0x850c_807e, 0x877e_0c7e, 0xbf89_fffb),
        (WaveSize::Wave64, 0x858c_807e, 0x87fe_0c7e, 0xbf89_fffb),
        (WaveSize::Wave64, 0x858c_807e, 0x87ea_0c7e, 0xbf87_fffb),
    ] {
        let mut words = [
            0xbe88_0380,
            0x8008_8108,
            0xbf0a_8408,
            select,
            narrow,
            latch,
            0xbf81_0000,
        ];
        assert_eq!(prove(&graph(&words), wave).unwrap()[&1], Bound::Constant(4));
        for (n, replacement) in [
            (1, 0x8008_8008),
            (2, 0xbf0a_8409),
            (3, select ^ 0xfefe),
            (4, narrow ^ 0x0f00_0000),
            (5, latch ^ 0x10000),
        ] {
            let mut bad = words;
            bad[n] = replacement;
            assert_eq!(prove(&graph(&bad), wave), Err("loop progress unproved"));
        }
        words[4] = 0x877e_0c7e;
        if wave == WaveSize::Wave64 {
            assert!(prove(&graph(&words), wave).is_err());
        }
    }
}

#[test]
fn high_word_writes_invalidate_a_pending_mask_and_early_exits_only_shorten_the_loop() {
    let mut code = [
        0xbe88_0380,
        0x8008_8108,
        0xbf0a_8408,
        0x858c_807e,
        0xbf80_0000,
        0x87fe_0c7e,
        0xbf88_0002,
        0xbf80_0000,
        0xbf82_fff8,
        0xbf81_0000,
    ];
    let check = |words: &[u32]| prove(&graph(words), WaveSize::Wave64);
    assert_eq!(check(&code).unwrap()[&1], Bound::Constant(4));
    for (at, replacement) in [
        (4, 0xbe8d_0381),
        (4, 0xbe8c_0381),
        (4, 0xbf86_0002),
        (5, 0xbefe_040e),
        (6, 0xbf89_0002),
    ] {
        let mut bad = code;
        bad[at] = replacement;
        assert_eq!(check(&bad), Err("loop progress unproved"));
    }
    code[7] = 0xbefe_040e;
    assert_eq!(check(&code).unwrap()[&1], Bound::Constant(4));
}

#[test]
fn pre_step_guard_checks_reachability_and_domain_endpoints() {
    let mut code = [
        0xbe88_0380,
        0xbf0a_8408,
        0xbf84_0002,
        0x8008_8208,
        0xbf82_fffc,
        0xbf81_0000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(3)
    );
    code[1] = 0xbf0b_8408;
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(4)
    );
    code[1] = 0xbf0a_c108;
    rejected(&code);
    code[1] = 0xbf07_8008;
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(1)
    );
}

#[test]
fn exec_exit_with_lane_predicate() {
    let mut words = [
        0xbe88_0380,
        0x7da2_04f9,
        0x8686_0008,
        0x7c22_06f0,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fffa,
        0xbf81_0000,
    ];
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        for (reset, bound) in [(0xc1, 1), (0xc4, 4), (0x80, 1u64 << 32)] {
            words[0] = 0xbe88_0300 | reset;
            assert_eq!(
                prove(&graph(&words), wave).unwrap()[&1],
                Bound::Constant(bound)
            );
        }
    }
    for (index, bad) in [
        (2, 0x8606_0008),
        (2, 0x8686_0009),
        (2, 0x8684_0008),
        (2, 0x8696_0008),
        (2, 0x8486_0008),
        (2, 0x8686_8008),
        (3, 0xbefe_03c1),
        (4, 0xbf89_0002),
        (5, 0x8108_8208),
    ] {
        let mut changed = words;
        changed[index] = bad;
        rejected(&changed);
    }
}

#[test]
fn nand_to_an_unrelated_scalar_preserves_mask_progress() {
    let mut code = [
        0xbe8c037e, 0x7e140502, 0x7da4040a, 0x8c108181, 0x8a0c7e0c, 0xbefe030c, 0xbf85fffa,
        0xbf810000,
    ];
    let g = graph(&code);
    assert_eq!(g.nodes[3].inst.name(), "S_NAND_B32");
    assert_eq!(
        prove(&g, WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(32)
    );
    for overwrite in [0x8c7e8181, 0x8c0c8181] {
        code[3] = overwrite;
        rejected(&code);
    }
    code[3] = 0x8c108181;
    code[4] = 0x8c0c7e0c;
    rejected(&code);
}

#[test]
fn nand_can_clobber_induction_or_its_guard() {
    let mut code = [
        0xbe880380, 0x80088208, 0x8c108181, 0xbf0a8508, 0xbf800000, 0xbf85fffb, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(3)
    );
    code[2] = 0x8c088181;
    rejected(&code);
    code[2] = 0xbf800000;
    code[4] = 0x8c108181;
    rejected(&code);
}

#[test]
fn scalar_logic_preserves_only_nonoverlapping_mask_words() {
    for op in [0x8b00_0000, 0x8c00_0000, 0x8d00_0000, 0x8e00_0000] {
        let mut code = [
            0x7e14_0502,
            0x7d84_040a,
            op | 0x0051_0c08,
            0x8afe_6a7e,
            0xbf89_fffb,
            0xbf81_0000,
        ];
        assert_eq!(
            prove(&graph(&code), WaveSize::Wave64).unwrap()[&0],
            Bound::Constant(64)
        );
        code[2] = op | 0x00d0_0c08;
        assert_eq!(
            prove(&graph(&code), WaveSize::Wave64).unwrap()[&0],
            Bound::Constant(64)
        );
        code[2] = op | 0x007f_0c08;
        assert!(prove(&graph(&code), WaveSize::Wave64).is_err());
        code[2] = op | 0x00fe_0c08;
        assert!(prove(&graph(&code), WaveSize::Wave64).is_err());
    }
}

#[test]
fn induction_checks_final_add_and_signed_domain() {
    let mut code = [0xbe880380, 0x80088208, 0xbf0a8508, 0xbf85fffd, 0xbf810000];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(3)
    );
    code[1] = 0x80088008;
    rejected(&code);
    code[1] = 0x80088208;
    code[2] = 0xbf0ac108;
    rejected(&code);
    code[2] = 0xbf04c108;
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(1)
    );
}

#[test]
fn loaded_word_names_the_waited_definition() {
    let mut code = [
        0xf4000402, 0xfa000010, 0xbf8c0000, 0xbe880380, 0xbf800000, 0x80088108, 0xbf0a1008,
        0xbf85fffc, 0xbf810000,
    ];
    let bound = prove(&graph(&code), WaveSize::Wave32).unwrap()[&3];
    assert_eq!(
        bound,
        Bound::Loaded {
            node: 0,
            word: 0,
            signed: false,
            start: 0,
            step: 1
        }
    );
    assert_eq!(bound.iterations(|_, _| None), None);
    for word in [0, 1, 20, u32::MAX] {
        assert_eq!(
            bound.iterations(|n, w| ((n, w) == (0, 0)).then_some(word)),
            Some(u64::from(word.max(1)))
        );
    }
    code[4] = 0xbe900381;
    rejected(&code);
    code[4] = 0xbf800000;
    code[2] = 0xbf800000;
    rejected(&code);
}

#[test]
fn strict_first_lane_removal_on_every_return() {
    let mut code = [
        0xbf800000, 0x7e140502, 0x7d84040a, 0x8a7e6a7e, 0xbf800000, 0xbf89fffa, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&0],
        Bound::Constant(32)
    );
    code[0] = 0xbf840003;
    rejected(&code);
    code[0] = 0xbf800000;
    code[4] = 0xbefe030c;
    rejected(&code);
    code[4] = 0xbf800000;
    code[2] = 0x7d84060a;
    rejected(&code);
}

#[test]
fn inner_counter_must_reset_on_each_outer_entry() {
    let mut code = [
        0xbe880380, 0xbe890380, 0x80098109, 0xbf0a8409, 0xbf85fffd, 0x80088108, 0xbf0a8208,
        0xbf85fff9, 0xbf810000,
    ];
    let bounds = prove(&graph(&code), WaveSize::Wave32).unwrap();
    assert_eq!(bounds[&1], Bound::Constant(2));
    assert_eq!(bounds[&2], Bound::Constant(4));
    code[7] = 0xbf85fffa;
    rejected(&code);
}

#[test]
fn copied_remaining_mask_survives_only_transparent_instructions() {
    let mut code = [
        0xbefe030c, 0x7e140502, 0x7d84040a, 0x8a0e6a0c, 0xbe8c030e, 0xbf85fffa, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&0],
        Bound::Constant(32)
    );
    code[4] = 0xbe8c030f;
    rejected(&code);
    code[4] = 0xbe8c030e;
    code[0] = 0xbefe030b;
    rejected(&code);
}

#[test]
fn both_exits_must_guard_the_step() {
    let mut code = [
        0xbe880380, 0x80088108, 0xbf840004, 0xbf0a8408, 0xbe8c0380, 0xbf85fffb, 0xbf810000,
        0xbf0a8408, 0xbf85fff8, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(4)
    );
    code[4] = 0x800c810c;
    rejected(&code);
}

#[test]
fn mask_width_and_high_half_clobber() {
    let mut code = [
        0x7e140502, 0x7d84040a, 0x8afe6a7e, 0xbf800000, 0xbf89fffb, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave64).unwrap()[&0],
        Bound::Constant(64)
    );
    rejected(&code);
    code[3] = 0xbeff0381;
    assert!(prove(&graph(&code), WaveSize::Wave64).is_err());
}

#[test]
fn countdown_and_inclusive_step_check_the_last_value() {
    let mut code = [0xbe880383, 0x80888108, 0xbf078008, 0xbf85fffd, 0xbf810000];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(3)
    );
    code[1] = 0x80888208;
    rejected(&code);
    code[1] = 0x80088108;
    code[2] = 0xbf0b8508;
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(3)
    );
    code[2] = 0xbf0bc108;
    rejected(&code);
}

#[test]
fn copied_counter_cannot_alias_special_registers() {
    let mut code = [
        0xbe880380, 0x80088108, 0xbe8a0308, 0xbf0a840a, 0xbf85fffc, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(4)
    );
    code[2] = 0xbeff0308;
    code[3] = 0xbf0a847f;
    rejected(&code);
}

#[test]
fn remaining_and_exec_must_agree_on_all_entries_and_returns() {
    for (wave, save, restore, remove, bound) in [
        (WaveSize::Wave32, 0xbe8c037e, 0xbefe030c, 0x8a0c7e0c, 32),
        (WaveSize::Wave64, 0xbe8c047e, 0xbefe040c, 0x8a8c7e0c, 64),
    ] {
        let code = [
            0xbf800000, save, 0x7e140502, 0xbf800000, 0x7da4040a, 0xbf800000, remove, 0xbf800000,
            restore, 0xbf85fff8, 0xbf810000,
        ];
        assert_eq!(
            prove(&graph(&code), wave).unwrap()[&2],
            Bound::Constant(bound)
        );
        for (at, word) in [
            (0, 0xbf840001),
            (1, 0xbf800000),
            (2, 0x7e140503),
            (3, 0x7e040380),
            (4, 0x7da4060a),
            (5, 0x7e040380),
            (6, 0xbf800000),
            (7, 0xbf840001),
            (8, 0xbf800000),
        ] {
            let mut broken = code;
            broken[at] = word;
            assert!(prove(&graph(&broken), wave).is_err(), "{wave:?} at {at}");
        }
    }
}
#[test]
fn entry_effects_kill_only_the_written_mask() {
    for op in [0x92108181, 0x93108181, 0xb0100001] {
        let mut code = [
            0xbe8c037e, op, 0x7e140502, 0x7da4040a, 0x8a0c7e0c, 0xbefe030c, op, 0xbf85fffa,
            0xbf810000,
        ];
        assert_eq!(
            prove(&graph(&code), WaveSize::Wave32).unwrap()[&2],
            Bound::Constant(32)
        );
        for dst in [12, 126] {
            code[1] = (op & !0x007f0000) | dst << 16;
            rejected(&code);
        }
    }
    let mut code = [
        0xbe8c037e, 0x7d84040a, 0xd4c20010, 0x00000502, 0x7e140502, 0x7da4040a, 0x8a0c7e0c,
        0xbefe030c, 0xbf85fffb, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&3],
        Bound::Constant(32)
    );
    code[2] = 0xd4c2000c;
    rejected(&code);
    code[2] = 0xd4c20010;
    code[1] = 0x7da4040a;
    rejected(&code);
}

#[test]
fn copy_chain_keeps_the_original_exec_until_the_copy() {
    let mut code = [
        0xbe8e037e, 0xbf800000, 0xbe8c030e, 0x7e140502, 0x7da4040a, 0x8a0c7e0c, 0xbefe030c,
        0xbf85fffb, 0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave32).unwrap()[&3],
        Bound::Constant(32)
    );
    for overwrite in [0xbe8e0381, 0xbefe0381, 0xbf840001] {
        code[1] = overwrite;
        rejected(&code);
    }
}

#[test]
fn vop3_equality_requires_the_matching_key() {
    let mut code = [
        0xbe8c047e, 0x7e140502, 0xd4d2000a, 0x00001502, 0x8a8c7e0c, 0xbefe040c, 0xbf85fffa,
        0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave64).unwrap()[&1],
        Bound::Constant(64)
    );
    code[3] = 0x00001503;
    assert!(prove(&graph(&code), WaveSize::Wave64).is_err());
}

#[test]
fn relative_source_has_a_fixed_destination() {
    let mut code = [
        0xbe8c047e, 0x7e140502, 0x7da4040a, 0x7e148702, 0x8a8c7e0c, 0xbefe040c, 0xbf85fffa,
        0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave64).unwrap()[&1],
        Bound::Constant(64)
    );
    for op in [0x7e048702, 0x7e148502, 0x7e148902, 0x7e149102] {
        code[3] = op;
        assert!(prove(&graph(&code), WaveSize::Wave64).is_err());
    }
}

#[test]
fn sdwa_selects_the_saved_destination_by_wave_width() {
    for (wave, save, remove, restore, bound) in [
        (WaveSize::Wave32, 0xbe8c037e, 0x8a0c7e0c, 0xbefe030c, 32),
        (WaveSize::Wave64, 0xbe8c047e, 0x8a8c7e0c, 0xbefe040c, 64),
    ] {
        let mut code = [
            save, 0x7d840ef9, 0x06060c01, 0x7e140502, 0x7da4040a, remove, restore, 0xbf85fffb,
            0xbf810000,
        ];
        for control in [0x06060c01, 0x06069001] {
            code[2] = control;
            assert_eq!(
                prove(&graph(&code), wave).unwrap()[&2],
                Bound::Constant(bound)
            );
        }
        code[2] = 0x06068c01;
        assert!(prove(&graph(&code), wave).is_err());
        code[2] = 0x06068d01;
        assert_eq!(prove(&graph(&code), wave).is_ok(), wave == WaveSize::Wave32);
        code[1] = 0x7da40ef9;
        code[2] = 0x06060001;
        assert!(prove(&graph(&code), wave).is_err());
    }
}

#[test]
fn strict_lane_limit_exhausts_the_scalar_domain() {
    let mut words = [
        0xbe88_03c1,
        0x7da2_0408,
        0x7c22_06f0,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fffb,
        0xbf81_0000,
    ];
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        for (init, visits) in [(0xc1, 1), (0xd0, 16), (0x80, 1u64 << 32)] {
            words[0] = 0xbe88_0300 | init;
            assert_eq!(
                prove(&graph(&words), wave).unwrap()[&1],
                Bound::Constant(visits)
            );
        }
        words[1] = 0x7d22_0408;
        assert_eq!(
            prove(&graph(&words), wave).unwrap()[&1],
            Bound::Constant(1u64 << 31)
        );
        words[1] = 0x7da2_0408;
    }
    for (slot, bad) in [
        (1, 0x7da2_0409),
        (1, 0x7da6_0408),
        (2, 0xbefe_04c1),
        (3, 0xbf89_0002),
        (4, 0x8108_8208),
        (4, 0x8109_8109),
        (4, 0xbf80_0000),
    ] {
        let mut changed = words;
        changed[slot] = bad;
        rejected(&changed);
    }
}

#[test]
fn changing_unsigned_limit_cannot_survive_the_last_pretest() {
    let words = [
        0xbe88_03c4,
        0xbf0a_0608,
        0xbf84_0003,
        0x8108_8108,
        0x8106_8106,
        0xbf82_fffb,
        0xbf81_0000,
    ];
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        assert_eq!(prove(&graph(&words), wave).unwrap()[&1], Bound::Constant(4));
        for (at, bad) in [
            (1, 0xbf0b_0608),
            (1, 0xbf0a_0806),
            (2, 0xbf85_0003),
            (3, 0x8108_8208),
            (4, 0x8108_8108),
            (4, 0xbe88_03c4),
        ] {
            let mut changed = words;
            changed[at] = bad;
            assert!(prove(&graph(&changed), wave).is_err());
        }
    }
}

#[test]
fn addk_preserves_disjoint_unsigned_progress() {
    let mut words = [
        0xbe88_03c4,
        0xbf0a_0908,
        0xbf84_0003,
        0xb789_fffd,
        0x8108_8108,
        0xbf82_fffb,
        0xbf81_0000,
    ];
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        for (reset, visits) in [(0xc1, 1), (0xc4, 4), (0x80, 1u64 << 32)] {
            words[0] = 0xbe88_0300 | reset;
            assert_eq!(
                prove(&graph(&words), wave).unwrap()[&1],
                Bound::Constant(visits)
            );
        }
        for (at, bad) in [(3, 0xb788_ffff), (3, 0xb788_0001), (4, 0x8108_8208)] {
            let mut changed = words;
            changed[at] = bad;
            assert!(prove(&graph(&changed), wave).is_err());
        }
        let mut clobber = words;
        clobber.swap(2, 3);
        clobber[3] = 0xbf84_0002;
        assert!(prove(&graph(&clobber), wave).is_err());
    }
}

#[test]
fn scalar_pretest_must_dominate_each_update() {
    let words = [
        0xbe88_03c4,
        0xbf80_0000,
        0xbf0a_0608,
        0xbf80_0000,
        0xbf84_0002,
        0x8108_8108,
        0xbf82_fffa,
        0xbf81_0000,
    ];
    assert_eq!(
        prove(&graph(&words), WaveSize::Wave32).unwrap()[&1],
        Bound::Constant(4)
    );
    for (at, bad) in [(1, 0xbf85_0003), (3, 0xbf0a_0609), (3, 0x8106_8106)] {
        let mut changed = words;
        changed[at] = bad;
        rejected(&changed);
    }
}

#[test]
fn saved_group_retires_even_with_a_descriptor_read() {
    for (wave, save, remove, limit) in [
        (WaveSize::Wave64, 0xbe8c246a, 0x8afe7e0c, 64),
        (WaveSize::Wave32, 0xbe8c3c6a, 0x8a7e7e0c, 32),
    ] {
        let code = [
            0x7e140502, 0x7d84040a, save, 0xf42c0402, 0xfa000010, 0xbf8c0000, remove, 0xbf89fff8,
            0xbf810000,
        ];
        assert_eq!(
            prove(&graph(&code), wave).expect("saved first-key rank")[&0],
            Bound::Constant(limit)
        );
        for (at, replacement) in [
            (1, 0x7d84060a),
            (2, save - 2),
            (3, 0xf42c0202),
            (6, remove + 2),
            (7, 0xbf88fff8),
        ] {
            let mut bad = code;
            bad[at] = replacement;
            assert!(prove(&graph(&bad), wave).is_err(), "{wave:?} {at}");
        }
    }
}

#[test]
fn wave64_consumed_key_is_not_the_saved_rank() {
    let code = [
        0x7ed40502, 0x7d8404f9, 0x06868a6a, 0xbe8c240a, 0xf42c0402, 0xfa000010, 0xbf8c0000,
        0x7e040280, 0x8afe0a0c, 0xbf89fff6, 0xbf810000,
    ];
    let g = graph(&code);
    assert_eq!(g.nodes[0].inst.field("VDST"), Some(106));
    assert_eq!(g.nodes[1].inst.field("SDST"), Some(10));
    assert_eq!(
        prove(&g, WaveSize::Wave64).expect("consumed key")[&0],
        Bound::Constant(64)
    );
    for (at, replacement) in [
        (0, 0x7ed40503),
        (1, 0x7d8406f9),
        (2, 0x06868a69),
        (2, 0x06068a6a),
        (2, 0x06860a6a),
        (2, 0x04868a6a),
        (2, 0x06968a6a),
        (3, 0xbe8c2408),
        (4, 0xf42c0202),
        (7, 0xbe8d0380),
        (7, 0xbe8b0380),
        (8, 0x8afe0a0e),
        (8, 0x8afe0e0c),
        (9, 0xbf88fff6),
    ] {
        let mut bad = code;
        bad[at] = replacement;
        assert!(prove(&graph(&bad), WaveSize::Wave64).is_err(), "{at}");
    }
}

#[test]
fn wave64_nonempty_exec_does_not_prove_a_nonempty_removed_group() {
    let code = [
        0xbf880006, 0x7daa0f02, 0xbf880004, 0x7c060f02, 0x8afe6a7e, 0xbf880001, 0xbf82fff9,
        0xbf810000,
    ];
    assert_eq!(
        prove(&graph(&code), WaveSize::Wave64),
        Err("loop progress unproved")
    );
}

#[test]
fn discard_scalar_effects_preserve_only_disjoint_ranks() {
    for (op, name, clobber, scc) in [
        (0xbf0d_0c08, "S_BITCMP1_B32", None, true),
        (0xb388_1234, "S_CMPK_LT_I32", None, true),
        (0xb810_1234, "S_MULK_I32", Some(0xb808_1234), false),
        (0xbe90_2d08, "S_QUADMASK_B64", Some(0xbe88_2d08), true),
    ] {
        let code = [
            0xbe88_0380,
            0x8008_8208,
            op,
            0xbf0a_8508,
            0xbf80_0000,
            0xbf85_fffb,
            0xbf81_0000,
        ];
        let g = graph(&code);
        assert_eq!(g.nodes[2].inst.name(), name);
        for wave in [WaveSize::Wave32, WaveSize::Wave64] {
            assert_eq!(
                prove(&g, wave).expect("disjoint rank")[&1],
                Bound::Constant(3)
            );
            let mut bad = code;
            bad[2] = clobber.unwrap_or(0xbe88_0380);
            assert!(prove(&graph(&bad), wave).is_err());
            let mut guard = code;
            guard.swap(2, 4);
            assert_eq!(prove(&graph(&guard), wave).is_err(), scc, "{name}");
        }
    }
}

#[test]
fn cmpk_lg_reads_the_rank_but_replaces_scc() {
    let code = [
        0xbe880380, 0x80088208, 0xb5081234, 0xbf0a8508, 0xbf800000, 0xbf85fffb, 0xbf810000,
    ];
    let g = graph(&code);
    assert_eq!(g.nodes[2].inst.name(), "S_CMPK_LG_U32");
    assert_eq!(g.nodes[2].inst.field("SDST"), Some(8));
    for wave in [WaveSize::Wave32, WaveSize::Wave64] {
        assert_eq!(
            prove(&g, wave).expect("read-only rank")[&1],
            Bound::Constant(3)
        );
        for (at, replacement) in [(2, 0xbe880380), (4, 0xb5101234)] {
            let mut bad = code;
            bad[at] = replacement;
            assert_eq!(prove(&graph(&bad), wave), Err("loop progress unproved"));
        }
    }
}

#[test]
fn wave64_counter_gates_active_lanes_not_the_complement() {
    let code = [
        0xbe88_03c4,
        0xbf88_000e,
        0xbf0a_0608,
        0x85ea_807e,
        0x8b8c_7e6a,
        0xbeea_040c,
        0x878e_0c0e,
        0x87fe_0c7e,
        0xbf86_0007,
        0xbe90_047e,
        0x7c22_0f02,
        0xbefe_0410,
        0x8108_8108,
        0x7da4_0e82,
        0xbf88_0001,
        0xbf82_fff1,
        0xbf81_0000,
    ];
    let check = |words: &[u32]| prove(&graph(words), WaveSize::Wave64);
    assert_eq!(check(&code).expect("active gate")[&1], Bound::Constant(4));
    for (at, replacement) in [
        (2, 0xbf0a_0609),
        (3, 0x85ea_7e80),
        (4, 0x8b8c_7e0a),
        (4, 0x8b8c_0a6a),
        (6, 0xbe8d_0381),
        (6, 0xbeff_0381),
        (6, 0xbf85_0001),
        (7, 0x87fe_0c0e),
        (10, 0xbe91_0381),
        (11, 0xbefe_0412),
        (12, 0x8108_8208),
        (14, 0xbf89_0001),
        (14, 0xbf80_0000),
    ] {
        let mut bad = code;
        bad[at] = replacement;
        assert_eq!(check(&bad), Err("loop progress unproved"), "{at}");
    }
}

#[test]
fn wave64_saved_subset_needs_the_counter_even_if_float_hits_nothing() {
    let mut words = [
        0xbe88_0380,
        0xbf0a_8308,
        0x85ea_807e,
        0x8b8c_7e6a,
        0x87fe_0c7e,
        0xbe90_047e,
        0x7c06_0f02,
        0x8afe_6a10,
        0xbf88_0002,
        0x8108_8108,
        0xbf82_fff6,
        0xbf81_0000,
    ];
    let check = |words: &[u32]| prove(&graph(words), WaveSize::Wave64);
    assert_eq!(check(&words).unwrap()[&1], Bound::Constant(4));
    words[7] = 0x8afe_106a;
    assert_eq!(check(&words), Err("loop progress unproved"));
    words[7] = 0x8afe_6a10;
    words[1] = 0xb508_1234;
    assert_eq!(check(&words), Err("loop progress unproved"));
}
