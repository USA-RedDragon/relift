//! Discovery of `sup.dol`: a conditional return (`beqlr`) falls through to
//! the next instruction, which discovery must lift (it is the next
//! function's first instruction here).

const SUP: &[u8] = include_bytes!("../../formats/tests/prog/sup.dol");

const BASE: u32 = 0x8000_3100;
const BLR: u32 = 0x4e80_0020;

fn fixture(text: &[u32], data: &[u32]) -> relift_guest::Module {
    let mut words = vec![0_u32; 64];
    words[0] = 0x100;
    words[18] = BASE;
    words[36] = 4 * text.len() as u32;
    words[7] = words[0] + words[36];
    words[25] = BASE + 0x100;
    words[43] = 4 * data.len() as u32;
    words[56] = BASE;
    words.extend(text);
    words.extend(data);
    let bytes: Vec<_> = words.into_iter().flat_map(u32::to_be_bytes).collect();
    relift_gc::program::module(&bytes).expect("a DOL")
}

#[test]
fn a_pointer_to_a_float_pool_is_not_a_callback() {
    let m = fixture(&[BLR, 0x3f80_0000, 0, BLR], &[BASE + 4, BASE + 12]);
    let fe = relift_gc::frontend::Gekko::default();
    let a = relift_analyze::discover(&fe, &m);
    assert!(a.functions.contains_key(&u64::from(BASE + 12)));
    assert!(!a.functions.contains_key(&u64::from(BASE + 4)));
}

#[test]
fn neither_the_address_nor_a_physical_alias_makes_a_string_code() {
    let m = fixture(
        &[
            0x3c60_8000,
            0x3863_3110,
            0x3880_3114,
            BLR,
            0x4d65_7472,
            0x6f77_6572,
            0x4300_0000,
            0,
        ],
        &[],
    );
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    assert_eq!(
        a.functions.keys().copied().collect::<Vec<_>>(),
        [u64::from(BASE)]
    );
}

#[test]
fn a_string_that_starts_with_a_branch_is_not_a_function() {
    let m = fixture(
        &[
            BLR,
            0x4865_6c6c,
            0x6f2c_2077,
            0x6f72_6c64,
            0x2100_0000,
            0x4800_0004,
            BLR,
        ],
        &[BASE + 4, BASE + 8, BASE + 20],
    );
    let fe = relift_gc::frontend::Gekko::default();
    let a = relift_analyze::discover(&fe, &m);
    assert!(a.functions.contains_key(&u64::from(BASE + 20)));
    assert!(!a.functions.contains_key(&u64::from(BASE + 4)));
    assert!(!a.functions.contains_key(&u64::from(BASE + 8)));
}

#[test]
fn an_inline_switch_table_is_data_but_its_cases_are_code() {
    let m = fixture(
        &[
            0x2803_0001,
            0x4d81_0020,
            0x3c80_8000,
            0x3884_3120,
            0x5463_103a,
            0x7c04_182e,
            0x7c09_03a6,
            0x4e80_0420,
            BASE + 40,
            BASE + 44,
            BLR,
            BLR,
        ],
        &[BASE + 36],
    );
    let fe = relift_gc::frontend::Gekko::default();
    let a = relift_analyze::discover(&fe, &m);
    let covered = |offset| {
        a.functions
            .values()
            .any(|f| f.insts.contains_key(&u64::from(BASE + offset)))
    };
    assert!(covered(40) && covered(44));
    assert!(!covered(32) && !covered(36));
}

#[test]
fn a_conditional_returns_fall_through_is_lifted() {
    let m = relift_gc::program::module(SUP).expect("a DOL");
    let fe = relift_gc::frontend::Gekko::default();
    let a = relift_analyze::discover(&fe, &m);
    let word = |pc: u64| {
        let b = m.bytes_at(pc).expect("in the DOL");
        u32::from_be_bytes([b[0], b[1], b[2], b[3]])
    };
    // Every conditional bclr (BO not "always", LK 0) is followed by lifted code.
    let mut seen = 0;
    for f in a.functions.values() {
        for &pc in f.insts.keys() {
            let w = word(pc);
            let bclr = w >> 26 == 19 && (w >> 1) & 0x3FF == 16 && w & 1 == 0;
            if bclr && (w >> 21) & 0x14 != 0x14 {
                seen += 1;
                assert!(
                    a.functions
                        .values()
                        .any(|g| g.insts.contains_key(&(pc + 4))),
                    "the fall-through of {w:#010x} at {pc:#x} is lifted"
                );
            }
        }
    }
    assert!(seen > 0, "sup.dol has a conditional return");
}

#[test]
fn a_page_aligned_callback_argument_is_lifted() {
    use relift_guest::{Module, Root, RootKind, Section, SectionKind};
    let base = 0x8001_0000;
    let mut image = vec![0u8; 0x2004];
    let words: [u32; 5] = [
        0x3c80_8001,
        0x38a0_0003,
        0x3884_2000,
        0x4800_0009,
        0x4e80_0020,
    ];
    for (dst, word) in image[0x100..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
        dst.copy_from_slice(&word.to_be_bytes());
    }
    for at in [0, 0x114, 0x2000] {
        image[at..at + 4].copy_from_slice(&0x4e80_0020u32.to_be_bytes());
    }
    let m = Module {
        name: "callback".into(),
        base,
        sections: vec![Section {
            addr: base,
            size: image.len() as u64,
            kind: SectionKind::Code,
        }],
        image,
        roots: vec![Root {
            addr: base + 0x100,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let fe = relift_gc::frontend::Gekko::broadway();
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let analysis = relift_analyze::discover(&fe, &m);
    assert!(analysis.functions.contains_key(&(base + 0x2000)));
    assert!(!analysis.functions.contains_key(&base));
}

fn page_aligned_probe(words: &[u32], target_kind: relift_guest::SectionKind) -> bool {
    use relift_guest::{Module, Root, RootKind, Section, SectionKind};
    let base = 0x8001_0000;
    let target = base + 0x1000;
    let mut image = vec![0; 0x1004];
    for (dst, word) in image.as_chunks_mut::<4>().0.iter_mut().zip(words) {
        dst.copy_from_slice(&word.to_be_bytes());
    }
    image[0x1000..].copy_from_slice(&0x8001_0100u32.to_be_bytes());
    let m = Module {
        name: "literal".into(),
        base,
        image,
        sections: vec![
            Section {
                addr: base,
                size: 0x1000,
                kind: SectionKind::Code,
            },
            Section {
                addr: target,
                size: 4,
                kind: target_kind,
            },
        ],
        roots: vec![Root {
            addr: base,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let fe = relift_gc::frontend::Gekko::broadway();
    let m = relift_gc::program::with_physical_roots(&fe, m);
    m.roots.iter().any(|r| r.addr == target)
}

#[test]
fn a_completed_callback_routed_through_ctr_is_rooted() {
    assert!(page_aligned_probe(
        &[0x3c80_8001, 0x3884_1000, 0x7c89_03a6, 0x4e80_0420,],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn a_load_address_does_not_turn_an_embedded_literal_into_a_function() {
    assert!(!page_aligned_probe(
        &[0x3c80_8001, 0x8084_1000, 0x4e80_0020,],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn a_completed_address_used_only_to_store_data_is_not_a_code_pointer() {
    assert!(!page_aligned_probe(
        &[0x3c80_8001, 0x3884_1000, 0x9064_0000, 0x4e80_0020,],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn a_load_base_left_in_an_argument_register_does_not_root_a_callback() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x8064_0000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn an_argument_used_through_a_derived_load_base_is_not_a_callback() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x38a4_0004,
            0x8065_fffc,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn an_argument_used_through_chained_store_base_arithmetic_is_not_a_callback() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x38a4_0004,
            0x38c5_0004,
            0x9066_fff8,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn spilled_derived_load_base_is_not_a_callback_argument() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x38a4_0004,
            0x90a1_0008,
            0x80c1_0008,
            0x8066_fffc,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_direct_spill_reloaded_as_a_load_base_is_not_a_callback_store() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x9081_0008,
            0x80c1_0008,
            0x8066_0000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn an_indexed_stack_store_invalidates_a_possible_spill_alias() {
    use relift_guest::SectionKind::Code;
    let spill = [0x3d80_8001, 0x398c_0ffc, 0x9181_0008];
    let branch = [0x80a1_0008, 0x38a5_0004, 0x7ca9_03a6, 0x4e80_0420];
    assert!(page_aligned_probe(
        &[spill.as_slice(), &branch].concat(),
        Code
    ));
    let clobber = [0x7c61_392e];
    assert!(!page_aligned_probe(
        &[spill.as_slice(), &clobber, &branch].concat(),
        Code,
    ));
}

const PAGE_R12: &[u32] = &[0x3d80_8001, 0x398c_1000];
const NONPAGE_R12: &[u32] = &[0x3d80_8001, 0x398c_0ffc];
const SP_ALIAS: u32 = 0x3be1_0000;
const SP_ALIAS_PLUS4: u32 = 0x3be1_0004;
const SPILL_R12: u32 = 0x9181_0008;
const RELOAD_R5: u32 = 0x80a1_0008;
const FINISH_RELOAD: &[u32] = &[0x38a5_0004, 0x7ca9_03a6, 0x4e80_0420];
const CALL_BL: &[u32] = &[0x4800_0009, 0x4e80_0020, 0x4e80_0020];
fn review_probe(parts: &[&[u32]]) -> bool {
    page_aligned_probe(&parts.concat(), relift_guest::SectionKind::Code)
}

#[test]
fn reassociated_load_base_stored_to_global_is_not_code() {
    assert!(!review_probe(&[
        NONPAGE_R12,
        &[0x38ac_0004, 0x8065_0000, 0x90a8_0000, 0x4e80_0020,]
    ]));
}

#[test]
fn unrelated_data_load_does_not_suppress_a_global_callback_store() {
    assert!(review_probe(&[
        NONPAGE_R12,
        &[0x38ac_0004, 0x8064_0000, 0x90a8_0000, 0x4e80_0020,]
    ]));
}

#[test]
fn a_frame_alias_write_clobbers_a_stack_spill() {
    assert!(!review_probe(&[
        NONPAGE_R12,
        &[SP_ALIAS, SPILL_R12, 0x907f_0008, RELOAD_R5,],
        FINISH_RELOAD
    ]));
}

#[test]
fn an_offset_frame_alias_write_clobbers_a_stack_spill() {
    assert!(!review_probe(&[
        NONPAGE_R12,
        &[SP_ALIAS_PLUS4, SPILL_R12, 0x907f_0004, RELOAD_R5,],
        FINISH_RELOAD
    ]));
}

#[test]
fn a_frame_alias_write_to_a_different_slot_preserves_the_spill() {
    assert!(review_probe(&[
        NONPAGE_R12,
        &[SP_ALIAS, SPILL_R12, 0x907f_000c, RELOAD_R5,],
        FINISH_RELOAD
    ]));
}

const CALL_STACK_CTR: &[u32] = &[
    0x4800_0009,
    0x4e80_0020,
    0x8121_0008,
    0x7d29_03a6,
    0x4e80_0420,
];

#[test]
fn a_live_outgoing_callback_survives_an_unrelated_caller_reload() {
    assert!(review_probe(&[
        PAGE_R12,
        &[SPILL_R12, 0x8161_0008],
        CALL_STACK_CTR
    ]));
}

#[test]
fn a_live_outgoing_callback_is_recognized_without_a_caller_reload() {
    assert!(review_probe(&[PAGE_R12, &[SPILL_R12], CALL_STACK_CTR]));
}

#[test]
fn overwritten_outgoing_word_does_not_supply_the_callee_callback() {
    assert!(!review_probe(&[
        PAGE_R12,
        &[SPILL_R12, 0x9061_0008],
        CALL_STACK_CTR
    ]));
}

#[test]
fn a_frame_alias_spill_reloaded_as_a_base_is_not_code() {
    assert!(!review_probe(&[
        &[0x3c80_8001, 0x3884_1000],
        &[SP_ALIAS, 0x909f_0008, 0x80df_0008, 0x8066_0000,],
        CALL_BL
    ]));
}

#[test]
fn a_frame_alias_reload_can_complete_a_real_callback() {
    assert!(review_probe(&[
        NONPAGE_R12,
        &[SP_ALIAS_PLUS4, 0x919f_0004, RELOAD_R5,],
        FINISH_RELOAD
    ]));
}

#[test]
fn subtracting_a_proven_constant_completes_a_ctr_callback() {
    assert!(review_probe(&[
        &[0x3d80_8001, 0x398c_1004],
        &[0x38e0_0004, 0x7ca7_6050, 0x7ca9_03a6, 0x4e80_0420,]
    ]));
}

#[test]
fn subtracting_an_unknown_register_does_not_make_a_callback() {
    assert!(!review_probe(&[
        &[0x3d80_8001, 0x398c_1004],
        &[0x7ca7_6050, 0x7ca9_03a6, 0x4e80_0420,]
    ]));
}

#[test]
fn overwritten_unmatched_stack_store_of_a_data_base_is_not_code() {
    assert!(!review_probe(&[
        PAGE_R12,
        &[SPILL_R12, 0x806c_0000, 0x9061_0008, 0x4e80_0020,]
    ]));
}

#[test]
fn a_different_stack_reload_does_not_make_a_data_base_into_code() {
    assert!(!review_probe(&[
        PAGE_R12,
        &[SPILL_R12, 0x806c_0000, 0x80c1_000c, 0x4e80_0020,]
    ]));
}
const CROSS_PAGE: &[u32] = &[0x3d80_8001, 0x398c_0ffc, 0x38ac_0004];
const ROUND_TRIP: &[u32] = &[0x3d80_8001, 0x398c_1000, 0x398c_0004, 0x38ac_fffc];
const CALLBACK_STORE: &[u32] = &[0x90a3_0000, 0x4e80_0020];
const CALLBACK_CALL: &[u32] = &[0x4800_0009, 0x4e80_0020, 0x4e80_0020];
const CALLBACK_BRANCH: &[u32] = &[0x7ca9_03a6, 0x4e80_0420];

fn assert_derived_callback(producer: &[u32], sink: &[u32]) {
    let words = [producer, sink].concat();
    assert!(page_aligned_probe(&words, relift_guest::SectionKind::Code));
}

#[test]
fn multi_step_callback_store_is_rooted() {
    assert_derived_callback(CROSS_PAGE, CALLBACK_STORE);
}

#[test]
fn multi_step_callback_argument_is_rooted() {
    assert_derived_callback(CROSS_PAGE, CALLBACK_CALL);
}

#[test]
fn multi_step_callback_ctr_branch_is_rooted() {
    assert_derived_callback(CROSS_PAGE, CALLBACK_BRANCH);
}

#[test]
fn round_trip_callback_store_is_rooted() {
    assert_derived_callback(ROUND_TRIP, CALLBACK_STORE);
}

#[test]
fn round_trip_callback_argument_is_rooted() {
    assert_derived_callback(ROUND_TRIP, CALLBACK_CALL);
}

#[test]
fn round_trip_callback_ctr_branch_is_rooted() {
    assert_derived_callback(ROUND_TRIP, CALLBACK_BRANCH);
}

#[test]
fn a_fresh_callback_definition_after_a_load_base_is_rooted() {
    assert!(page_aligned_probe(
        &[
            0x3cc0_8001,
            0x3886_1000,
            0x8064_0000,
            0x3886_1000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code
    ));
}

#[test]
fn a_callback_argument_survives_a_branch_join() {
    assert!(page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x4182_0008,
            0x6000_0000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_stored_callback_survives_a_branch_join() {
    assert!(page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x4182_0008,
            0x6000_0000,
            0x9083_0000,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn distinct_callback_definitions_do_not_survive_a_branch_join() {
    assert!(!page_aligned_probe(
        &[
            0x3cc0_8001,
            0x3886_1000,
            0x4182_0008,
            0x3886_1000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_load_on_one_path_marks_the_callback_at_a_branch_join() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x4182_0008,
            0x8064_0000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_callback_argument_survives_a_loop_back_edge() {
    assert!(page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x6000_0000,
            0x4182_fffc,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_disagreeing_copy_can_still_mark_a_common_definition_as_data() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x7c85_2378,
            0x4182_0008,
            0x38a0_0000,
            0x8065_0000,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_loop_back_edge_can_mark_a_callback_before_the_exit() {
    assert!(!page_aligned_probe(
        &[
            0x3c80_8001,
            0x3884_1000,
            0x4182_000c,
            0x8064_0000,
            0x4bff_fff8,
            0x4800_0009,
            0x4e80_0020,
            0x4e80_0020,
        ],
        relift_guest::SectionKind::Code,
    ));
}

#[test]
fn a_stored_address_into_a_marked_data_section_is_not_lifted() {
    let words = [0x3c80_8001, 0x6084_1000, 0x9083_0000, 0x4e80_0020];
    assert!(!page_aligned_probe(&words, relift_guest::SectionKind::Data));
    assert!(page_aligned_probe(&words, relift_guest::SectionKind::Code));
}

const GLOBAL_DATA_BASE_STORE: &[u32] = &[0x3d80_8001, 0x398c_1000, 0x806c_0004, 0x9188_000c];
const GLOBAL_RELOAD: &[u32] = &[0x8168_000c, 0x7d69_03a6, 0x4e80_0420];

#[test]
fn a_data_base_reloaded_from_a_global_is_rooted_at_the_ctr_branch() {
    assert!(review_probe(&[GLOBAL_DATA_BASE_STORE, GLOBAL_RELOAD]));
}

#[test]
fn a_data_base_reloaded_from_an_absolute_global_is_rooted_at_the_ctr_branch() {
    assert!(review_probe(&[
        &[0x3d08_8001, 0x3908_2000],
        GLOBAL_DATA_BASE_STORE,
        GLOBAL_RELOAD,
    ]));
}

#[test]
fn storing_a_data_base_without_a_branch_does_not_root_it() {
    assert!(!review_probe(&[GLOBAL_DATA_BASE_STORE, &[0x4e80_0020]]));
}

#[test]
fn a_possible_global_alias_write_kills_the_reloaded_callback() {
    assert!(!review_probe(&[
        GLOBAL_DATA_BASE_STORE,
        &[0x9069_000c],
        GLOBAL_RELOAD,
    ]));
}

#[test]
fn changing_the_global_base_kills_the_reloaded_callback() {
    assert!(!review_probe(&[
        GLOBAL_DATA_BASE_STORE,
        &[0x3908_0004],
        GLOBAL_RELOAD,
    ]));
}

#[test]
fn a_disjoint_global_write_preserves_the_reloaded_callback() {
    assert!(review_probe(&[
        GLOBAL_DATA_BASE_STORE,
        &[0x9868_0010],
        GLOBAL_RELOAD,
    ]));
}

const FRAME_SPILL: &[u32] = &[
    0x3bc1_0028,
    0x3bbe_fff8,
    0x3d80_8001,
    0x398c_0ff8,
    0x919d_0000,
];
const RELOAD_AFTER_CALL: &[u32] = &[
    0x4800_0015,
    0x8161_0020,
    0x396b_0008,
    0x7d69_03a6,
    0x4e80_0420,
];

#[test]
fn a_stack_spill_survives_a_blr_only_leaf_call() {
    assert!(review_probe(&[
        FRAME_SPILL,
        RELOAD_AFTER_CALL,
        &[0x4e80_0020],
    ]));
}

#[test]
fn a_local_frame_spill_survives_a_blr_only_leaf_call() {
    assert!(review_probe(&[
        &[0x9421_ffc0],
        FRAME_SPILL,
        RELOAD_AFTER_CALL,
        &[0x4e80_0020],
    ]));
}

#[test]
fn a_callee_store_through_r1_invalidates_the_local_frame_spill() {
    assert!(!review_probe(&[
        &[0x9421_ffc0],
        FRAME_SPILL,
        RELOAD_AFTER_CALL,
        &[0x9061_0020, 0x4e80_0020],
    ]));
}

#[test]
fn a_callee_store_through_r3_invalidates_the_local_frame_spill() {
    assert!(!review_probe(&[
        &[0x9421_ffc0],
        FRAME_SPILL,
        &[0x3861_0020],
        RELOAD_AFTER_CALL,
        &[0x9003_0000, 0x4e80_0020],
    ]));
}

const HELLO: &[u8] = include_bytes!("../../formats/tests/prog/hello.dol");

/// libogc's `PPCEarlyInit` enters `PPCEarlyInitImpl` (0x800033C0) by an
/// `rfi` to its physical address 0x33C0: the physical constant makes its
/// cached alias a root.
#[test]
fn code_entered_by_its_physical_address_is_lifted() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    assert!(
        !relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8000_33C0)
    );
    let m = relift_gc::program::with_physical_roots(&fe, m);
    assert!(
        relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8000_33C0)
    );
}

/// newlib's `register_fini` (0x80003298) is reached only through the
/// `.ctors` table, a function pointer in a data section.
#[test]
fn code_named_by_a_pointer_in_data_is_lifted() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    assert!(m.roots.iter().any(|r| r.addr == 0x8000_3298));
    assert!(
        relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8000_3298)
    );
}

/// A case of `_vfprintf_r`'s format switch (0x800133FC): its jump table's
/// base is spilled to the stack at 692(r1) and reloaded before the `bctr`;
/// the analysis follows it through the stack slot.
#[test]
fn code_only_a_spilled_jump_table_reaches_is_lifted() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    assert!(
        a.functions
            .values()
            .any(|f| f.insts.contains_key(&0x8001_33FC)),
        "0x800133fc is lifted"
    );
}

const LESSON08: &[u8] = include_bytes!("../../formats/tests/prog/lesson08.dol");

/// libogc's `__SETVCDATTR` (0x80007D88) bounds its index with a conditional
/// return (`bgtlr` after `cmplwi r3,25`) and jumps through a table of
/// offsets from the table: its cases (0x80007EC8, one of them) are lifted.
#[test]
fn a_jump_table_bounded_by_a_conditional_return_is_followed() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(LESSON08).expect("a DOL");
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    let lifted = |pc: u64| a.functions.values().any(|f| f.insts.contains_key(&pc));
    assert!(lifted(0x8000_7D88), "the function is lifted");
    assert!(lifted(0x8000_7EC8), "a case of its jump table is lifted");
}

/// The runs of text discovery leaves, reported and never lifted: libogc's
/// argv block after `__app_start`'s branch (data), the unreachable tail of
/// `main`'s closing loop, and libogc functions nothing in the hello calls or
/// points at (`DCFlashInvalidate`, `ICEnable` and its neighbours,
/// `LCAllocOneTag` and its neighbours). `__ext_irq_handler` is covered: its
/// address is built with `lis r26` before a call and `addi r26` after it
/// (0x8000D310..18) and handed to `IRQ_Request`, a callback the constants
/// kept across the call show.
#[test]
fn the_hello_leaves_only_unreached_library_code_uncovered() {
    let fe = relift_gc::frontend::Gekko::default();
    let m = relift_gc::program::module(HELLO).expect("a DOL");
    let m = relift_gc::program::with_physical_roots(&fe, m);
    let a = relift_analyze::discover(&fe, &m);
    let starts: Vec<u64> = relift_gc::program::uncovered(&m, &a)
        .iter()
        .map(|r| r.0)
        .collect();
    assert_eq!(
        starts,
        [
            0x8000_3104,
            0x8000_3290,
            0x8000_d3f8,
            0x8000_d470,
            0x8000_d688
        ]
    );
}

/// libogc's Wii `PPCEarlyInit` builds the physical address with `lis`/`ori`
/// (not one `li`) before its `mtsrr0`/`rfi`: the two-instruction constant
/// still makes the cached alias a root.
#[test]
fn a_physical_entry_built_by_lis_and_ori_is_lifted() {
    use relift_guest::{Module, Root, RootKind, Section, SectionKind};
    let words: [u32; 8] = [
        0x3c60_0001, // lis r3,1
        0x6063_0010, // ori r3,r3,0x10
        0x7c7a_03a6, // mtsrr0 r3
        0x3860_3002, // li r3,0x3002
        0x7c7b_03a6, // mtsrr1 r3
        0x4c00_0064, // rfi
        0x4e80_0020, // blr (padding)
        0x4e80_0020, // blr
    ];
    let mut image = vec![0u8; 0x20];
    for (i, w) in words.iter().enumerate() {
        image[i * 4..][..4].copy_from_slice(&w.to_be_bytes());
    }
    // The target 0x10010 is 0x10 into a 0x20-byte-long second section.
    let base = 0x8000_0000u64;
    let mut image2 = vec![0u8; 0x10010 + 8];
    image2[..0x20].copy_from_slice(&image);
    image2[0x10010..][..4].copy_from_slice(&0x3860_0001u32.to_be_bytes());
    image2[0x10014..][..4].copy_from_slice(&0x4e80_0020u32.to_be_bytes());
    let m = Module {
        name: "t".into(),
        base,
        image: image2,
        sections: vec![Section {
            addr: base,
            size: 0x10018,
            kind: SectionKind::Code,
        }],
        roots: vec![Root {
            addr: base,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    let fe = relift_gc::frontend::Gekko::default();
    assert!(
        !relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8001_0010)
    );
    let m = relift_gc::program::with_physical_roots(&fe, m);
    assert!(
        relift_analyze::discover(&fe, &m)
            .functions
            .contains_key(&0x8001_0010)
    );
}
