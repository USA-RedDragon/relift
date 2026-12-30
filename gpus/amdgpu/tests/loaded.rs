use relift_gpu_amdgpu::{
    Isa,
    cfg::{Graph, progress::loaded::analyze},
};

const CODE: [u32; 17] = [
    0xf4200402, 0xfa000010, 0xbf8c0000, 0xbe880380, 0xbf0a1008, 0xbf840005, 0xf42c0602, 0xfa000040,
    0xbf8c0000, 0x81088108, 0xbf82fff9, 0xbe880383, 0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffc,
    0xbf810000,
];

fn graph(code: &[u32]) -> Graph {
    Graph::decode(Isa::Ps5, code).unwrap()
}

#[test]
fn ngg_loaded_loops_charge_every_header_and_the_last_test() {
    let plan = analyze(&graph(&CODE)).unwrap();
    assert_eq!(plan.loops().len(), 2);
    assert_eq!(plan.loops()[&3].load, 0);
    assert_eq!(plan.loops()[&10].start, 3);
    for word in [0, 1, 3, 4, u32::MAX] {
        let cost = (15 + 6 * u64::from(word) + 4 * u64::from(word.saturating_sub(3))) * 2;
        let slots = [(0, [word; 16])].into();
        assert_eq!(plan.work(2, cost, &slots), Ok(cost));
        assert_eq!(
            plan.work(2, cost - 1, &slots),
            Err("loop draw work exceeds budget")
        );
    }
    assert_eq!(
        plan.work(1, u64::MAX, &[(1, [1; 16])].into()),
        Err("loop full snapshot slot missing")
    );
    assert_eq!(
        plan.work(u64::MAX, u64::MAX, &[(0, [1; 16])].into()),
        Err("loop draw work exceeds budget")
    );
}

#[test]
fn ngg_loaded_loops_separate_loads_and_never_step_past_max() {
    let mut code = CODE.to_vec();
    code[3] = 0xbe8803c1;
    code[12] = 0xbf0a1108;
    code.splice(2..2, [0xf4200442, 0xfa000050]);
    let plan = analyze(&graph(&code)).unwrap();
    let slots = [(0, [u32::MAX; 16]), (1, [5; 16])].into();
    assert_eq!(plan.loops()[&4].start, u32::MAX);
    assert_eq!(plan.loops()[&11].load, 1);
    assert_eq!(plan.work(1, 24, &slots), Ok(24));
}

#[test]
fn ngg_loaded_loops_refuse_nested_and_prior_loop_loads() {
    let mut later = CODE.to_vec();
    later.splice(11..11, [0xf4200402, 0xfa000010, 0xbf8c0000]);
    assert_eq!(
        analyze(&graph(&later)).unwrap_err(),
        "bound load depends on prior loop or independence unproved"
    );
    let nested = [
        0xf4200402, 0xfa000010, 0xbf8c0000, 0xbe880380, 0xbf0a1008, 0xbf840007, 0xbe890380,
        0xbf0a1009, 0xbf840002, 0x81098109, 0xbf82fffc, 0x81088108, 0xbf82fff7, 0xbf810000,
    ];
    assert_eq!(
        analyze(&graph(&nested)).unwrap_err(),
        "nested loop or extra back edge"
    );
}

#[test]
fn ngg_loaded_loops_reject_unproved_progress() {
    for (index, replacement) in [
        (4, 0xbf041008),
        (9, 0x81088208),
        (8, 0xbe900381),
        (8, 0xbe880380),
        (6, 0xf4200402),
        (6, 0xf42c0402),
        (2, 0xbf800000),
        (5, 0xbf850005),
        (14, 0x80088108),
        (8, 0xbf840001),
        (0, 0xf4000402),
        (3, 0xbe880309),
    ] {
        let mut code = CODE;
        code[index] = replacement;
        assert!(analyze(&graph(&code)).is_err(), "{index} {replacement:x}");
    }
}

fn diamond() -> Vec<u32> {
    let mut code = CODE[..13].to_vec();
    code.extend([
        0xbf84000a, 0xbf0a0108, 0xbf840003, 0xbf0a0208, 0xbf850003, 0xbf820003, 0xbe890380,
        0xbf800000, 0xbf800000, 0x81088108, 0xbf82fff4, 0xbf810000,
    ]);
    code
}

#[test]
fn ngg_loaded_loops_charge_both_arms_of_forward_branches() {
    let mut code = diamond();
    for _ in 0..2 {
        let plan = analyze(&graph(&code)).unwrap();
        assert_eq!(plan.loops().len(), 2);
        assert_eq!(plan.loops()[&10].body_nodes, 12);
        let slots = [(0, [5; 16])].into();
        assert_eq!(plan.work(1, 77, &slots), Ok(77));
        assert!(plan.work(1, 76, &slots).is_err());
        code[14..=22].rotate_right(1);
    }
}

#[test]
fn ngg_loaded_loops_wait_at_header_before_first_compare() {
    use relift_gpu_amdgpu::cfg::progress::loaded::snapshot_sources;
    let mut code = [
        0xf4080104, 0xfa000020, 0xbf8c0000, 0xf4200402, 0xfa000010, 0xbe880380, 0xbf8cc07f,
        0xbf0a1008, 0xbf840002, 0x81088108, 0xbf82fffb, 0xbf810000,
    ];
    let (plan, loads) = snapshot_sources(&graph(&code), 8).expect("header wait");
    assert_eq!(loads[0].at, 2);
    assert_eq!(plan.loops()[&4].body_nodes, 5);
    let slots = [(2, [3; 16])].into();
    assert_eq!(plan.work(1, 25, &slots), Ok(25));
    assert!(plan.work(1, 24, &slots).is_err());
    for replacement in [0xbf8cc17f, 0xbf800000, 0xbe900380] {
        let mut bad = code;
        bad[6] = replacement;
        assert!(snapshot_sources(&graph(&bad), 8).is_err());
    }
    code.swap(6, 7);
    assert_eq!(
        snapshot_sources(&graph(&code), 8).unwrap_err(),
        "waited invariant bound load unproved"
    );
}

#[test]
fn ngg_loaded_loops_charge_forward_mask_branches() {
    for branch in [0xbf860003, 0xbf870003, 0xbf880003, 0xbf890003] {
        let mut code = diamond();
        code[15] = branch;
        let plan = analyze(&graph(&code)).expect("forward mask branch");
        assert_eq!(plan.loops()[&10].body_nodes, 12);
        let slots = [(0, [5; 16])].into();
        assert_eq!(plan.work(1, 77, &slots), Ok(77));
        assert!(plan.work(1, 76, &slots).is_err());
        for target in [0x0007, 0x0008, 0xfffc] {
            code[15] = (branch & 0xffff0000) | target;
            assert!(analyze(&graph(&code)).is_err());
        }
    }
}

#[test]
fn ngg_loaded_loops_reject_bypasses_and_clobbers() {
    for (index, replacement) in [
        (15, 0xbf840007),
        (17, 0xbf850005),
        (18, 0xbf820004),
        (15, 0xbf840008),
        (15, 0xbf84fffc),
        (19, 0xbe900380),
        (19, 0xbe880380),
        (19, 0x81088108),
        (12, 0xbf850001),
    ] {
        let mut code = diamond();
        code[index] = replacement;
        assert!(analyze(&graph(&code)).is_err(), "{index} {replacement:x}");
    }
}

#[test]
fn ngg_loaded_loops_pack_only_clobbers_its_destination() {
    use relift_gpu_amdgpu::cfg::progress::loaded::snapshot_sources;
    let mut code = CODE.to_vec();
    code.splice(
        0..0,
        [0x996b0c08, 0xf4080105, 0xfa000020, 0xbf8c0000, 0x996a0c08],
    );
    let (_, sources) = snapshot_sources(&graph(&code), 10).unwrap();
    assert_eq!(sources.len(), 1);
    for (at, dst) in [(0, 10), (0, 11), (4, 4), (4, 5), (4, 6), (4, 7)] {
        let mut bad = code.clone();
        bad[at] = 0x99000c08 | dst << 16;
        assert_eq!(
            snapshot_sources(&graph(&bad), 10).unwrap_err(),
            "descriptor not loaded from user root"
        );
    }
}

#[test]
fn ngg_loaded_loops_alu_and_carry_preserve_unrelated_roots() {
    use relift_gpu_amdgpu::cfg::progress::loaded::snapshot_sources;
    let mut code = CODE.to_vec();
    code.splice(
        0..0,
        [
            0x84940c08, 0x83ea0c08, 0x9aea0c08, 0xbe940b08, 0xd528140a, 0x00180902, 0xf4080105,
            0xfa000020, 0xbf8c0000,
        ],
    );
    assert_eq!(snapshot_sources(&graph(&code), 10).unwrap().1.len(), 1);
    for (at, inst) in [
        (0, 0x848a0c08),
        (1, 0x838b0c08),
        (2, 0x9a8a0c08),
        (3, 0xbe8b0b08),
        (4, 0xd5280a0a),
    ] {
        let mut bad = code.clone();
        bad[at] = inst;
        assert_eq!(
            snapshot_sources(&graph(&bad), 10).unwrap_err(),
            "descriptor not loaded from user root"
        );
    }
    code[4] = 0xd528150a;
    assert_eq!(
        snapshot_sources(&graph(&code), 10).unwrap_err(),
        "pending snapshot destination overlap"
    );
    code.insert(6, 0xbf8c0000);
    assert_eq!(
        snapshot_sources(&graph(&code), 10).unwrap_err(),
        "descriptor not loaded from user root"
    );
}

#[test]
fn ngg_loaded_loops_preserve_only_live_compare_results() {
    for op in [0x997d0c08, 0x9aea0c08, 0xbe940b08, 0x84940c08, 0x83ea0c08] {
        let mut code = CODE.to_vec();
        code[10] = 0xbf82fff8;
        code.insert(5, op);
        let plan = analyze(&graph(&code));
        if matches!(op, 0x84940c08 | 0x83ea0c08) {
            assert_eq!(plan.unwrap_err(), "unsigned strict compare unproved");
        } else {
            assert!(plan.is_ok(), "{op:x}: {plan:?}");
        }
    }
}

#[test]
fn ngg_loaded_loops_sdwa_carry_selects_vcc_or_sdst() {
    use relift_gpu_amdgpu::cfg::progress::loaded::snapshot_sources;
    let mut code = CODE.to_vec();
    code.splice(
        0..0,
        [
            0x50140ef9, 0x06061401, 0xbf8c0000, 0xf4080105, 0xfa000020, 0xbf8c0000,
        ],
    );
    for (sd, dst, accepted) in [
        (0, 20, true),
        (0, 10, true),
        (1, 10, false),
        (1, 20, true),
        (1, 21, false),
        (1, 125, false),
    ] {
        code[1] = 0x06060001 | sd << 15 | dst << 8;
        let g = graph(&code);
        let i = &g.nodes[0].inst;
        assert_eq!(i.encoding().name, "VOP2_VOP_SDWA_SDST_ENC");
        assert_eq!(i.field("SD"), Some(sd));
        assert_eq!(i.field("SDST"), Some(dst));
        let sources = snapshot_sources(&g, 10);
        if accepted {
            assert_eq!(sources.unwrap().1.len(), 1);
        } else {
            assert_eq!(sources.unwrap_err(), "descriptor not loaded from user root");
        }
    }
}

#[test]
fn ngg_loaded_loops_second_root_requires_both_entry_words() {
    use relift_gpu_amdgpu::cfg::progress::loaded::snapshot_sources;
    let mut code = CODE.to_vec();
    code.splice(
        0..0,
        [0xbf8a0000, 0xbf0d0c08, 0xf4080105, 0xfa000020, 0xbf8c0000],
    );
    assert!(snapshot_sources(&graph(&code), 10).is_ok());
    assert!(snapshot_sources(&graph(&code), 8).is_err());
    for mov in [0xbe8a0380, 0xbe8b0380] {
        let mut bad = code.clone();
        bad.splice(0..0, [0xbf850001, mov]);
        assert!(snapshot_sources(&graph(&bad), 10).is_err());
    }
    code.swap(1, 4);
    assert_eq!(
        snapshot_sources(&graph(&code), 10).unwrap_err(),
        "descriptor wait unproved"
    );
}

#[test]
fn ngg_loaded_loops_cross_prior_loop_only_with_frozen_descriptor() {
    use relift_gpu_amdgpu::cfg::progress::loaded::snapshot_sources;
    let mut code = CODE.to_vec();
    code.splice(11..11, [0xf4200402, 0xfa000050, 0xbf8c0000]);
    code.splice(0..0, [0xf4080104, 0xfa000020, 0xbf8c0000]);
    let (plan, loads) = snapshot_sources(&graph(&code), 8).unwrap();
    assert_eq!(loads.len(), 2);
    assert_eq!((loads[0].at, loads[0].offset), (2, 16));
    assert_eq!((loads[1].at, loads[1].offset), (11, 80));
    let slots = [(2, [2; 16]), (11, [5; 16])].into();
    assert_eq!(plan.work(1, 39, &slots), Ok(39));
    assert!(plan.work(1, 38, &slots).is_err());
    for (at, replacement, stop) in [
        (11, 0xbe850380, "descriptor not loaded from user root"),
        (15, 0xfa000051, "snapshot offset or controls"),
        (16, 0xbf800000, "waited invariant bound load unproved"),
    ] {
        let mut bad = code.clone();
        bad[at] = replacement;
        assert_eq!(snapshot_sources(&graph(&bad), 8).unwrap_err(), stop);
    }
}

#[test]
fn ngg_loaded_loops_select_only_complete_waited_descriptor_quads() {
    use relift_gpu_amdgpu::cfg::{
        progress::loaded::snapshot_sources, vertex_tables::ConstantSource,
    };
    for (word, quads) in [(0xf40c0504, 2), (0xf4100504, 4)] {
        for quad in 0..quads {
            let mut code = CODE.to_vec();
            code[0] = 0xf420040a + 2 * quad;
            code.splice(0..0, [word, 0xfa000020, 0xbf8c0000]);
            let (_, loads) = snapshot_sources(&graph(&code), 8).unwrap();
            assert_eq!(loads[0].source, ConstantSource::Buffer(32 + 16 * quad));
            for (at, clobber) in [
                (0, 0xbe890380),
                (2, 0xbf850001),
                (3, 0xbe940380 + (quad << 18)),
            ] {
                let mut bad = code.clone();
                bad.insert(at, clobber);
                assert!(snapshot_sources(&graph(&bad), 8).is_err());
            }
            let mut pending = code;
            pending.splice(0..0, [0xf4000504, 0xfa000000]);
            assert_eq!(
                snapshot_sources(&graph(&pending), 8).unwrap_err(),
                "pending snapshot destination overlap"
            );
        }
    }
}

#[test]
fn ngg_loaded_loops_bfm_descriptor() {
    use relift_gpu_amdgpu::cfg::{
        progress::loaded::snapshot_sources, vertex_tables::ConstantSource,
    };
    for at in [2, 3] {
        let mut code = CODE.to_vec();
        code.splice(0..0, [0xf4080104, 0xfa000020, 0xbf8c0000]);
        code.insert(at, 0x92d08080);
        let (_, loads) = snapshot_sources(&graph(&code), 8).unwrap();
        assert_eq!(loads[0].source, ConstantSource::Buffer(32));
        assert_eq!(
            snapshot_sources(&graph(&code), 10).unwrap_err(),
            "descriptor not loaded from user root"
        );
        for clobber in [0x92848080, 0x92868080, 0x92838080] {
            code[at] = clobber;
            assert_eq!(
                snapshot_sources(&graph(&code), 8).unwrap_err(),
                "descriptor not loaded from user root"
            );
        }
    }
}

#[test]
fn ngg_loaded_loops_bfm_preserves_compare() {
    let mut code = CODE.to_vec();
    code[10] = 0xbf82fff8;
    code.insert(5, 0x92d08080);
    assert!(analyze(&graph(&code)).is_ok());
    code[5] = 0x92908080;
    assert!(analyze(&graph(&code)).is_err());
    code.splice(5..6, [0x92d080ff, 31]);
    code[12] = 0xbf82fff7;
    assert!(analyze(&graph(&code)).is_ok());
    code[3] = 0xbe890380;
    code[4] = 0xbf0a1009;
    code[10] = 0x81098109;
    assert!(analyze(&graph(&code)).is_ok());
    code[5] = 0x928880ff;
    assert_eq!(analyze(&graph(&code)).unwrap_err(), "unit step unproved");
}

#[test]
fn ngg_loaded_loops_price_saved_exec_partitions() {
    let partition = [
        0x7e140502, 0x7d84040a, 0xbe90246a, 0xbf800000, 0x8afe6a10, 0xbf89fffa,
    ];
    let mut code = partition.to_vec();
    code.push(0xbf810000);
    let plan = analyze(&graph(&code)).unwrap();
    assert_eq!(plan.work(1, 385, &Default::default()), Ok(385));
    assert!(plan.work(1, 384, &Default::default()).is_err());
    for (at, word) in [
        (0, 0x7e140503),
        (1, 0x7d84040b),
        (2, 0xbe90240c),
        (3, 0xbe910380),
        (3, 0xbeeb0380),
        (3, 0xbf840001),
        (4, 0x8afe106a),
        (5, 0xbf88fffa),
    ] {
        let mut bad = code.clone();
        bad[at] = word;
        assert!(analyze(&graph(&bad)).is_err(), "{at}");
    }
    for at in [0, 1, 2] {
        let mut gap = code.clone();
        gap[5] = 0xbf89fff9;
        gap.insert(at, 0xbe8c0380);
        assert!(analyze(&graph(&gap)).is_ok());
        gap[at] = [0xbefe0480, 0xbe8a0380, 0xbeea0380][at];
        assert!(analyze(&graph(&gap)).is_err());
    }
    let mut mixed = CODE.to_vec();
    mixed.splice(16..16, partition);
    let plan = analyze(&graph(&mixed)).unwrap();
    assert_eq!(plan.loops().len(), 2);
    let slots = [(0, [5; 16])].into();
    assert_eq!(plan.work(1, 437, &slots), Ok(437));
}
