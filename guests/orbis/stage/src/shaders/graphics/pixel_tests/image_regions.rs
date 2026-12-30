use super::sampled_catalog as catalog_inputs;

const GUARDED: [u32; 30] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbefc0303, 0xbe9e047e, 0xbefe0a7e,
    0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xf0800f09, 0x00820402, 0xbf8c0000, 0xbf068002,
    0xbf840007, 0xf4000500, 0xfa000030, 0xbf8cc07f, 0xf0800f09, 0x00820402, 0xbf8c0000, 0x7e080214,
    0xbefe041e, 0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
];

#[test]
fn sampled_uniform_region_reuses_binding_and_guards_reads() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 3, 0xc0000, 0, 1]);
    let c = launch(&GUARDED).expect("uniform guarded sample and load");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    let plan = &c.pixel_snapshots[key];
    assert_eq!(plan.samples, [[0, 8]]);
    assert_eq!(plan.word_count(), 13);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains("{ 1, 1, 48, 0, 0, 3, 0, 1, false }"));
    assert!(text.contains(".version = 7, .load_count = 1"));
    assert_eq!(
        spv.windows(4)
            .filter(|w| w[0] == 0x40047 && w[2] == 33 && w[3] == 3)
            .count(),
        1
    );
    if let Some(dir) = std::env::var_os("RELIFT_BRANCH_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv
            .iter()
            .flat_map(|word| word.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("branch.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("branch.inc"), text.as_bytes()).unwrap();
    }
    let mut opposite = GUARDED;
    opposite[16] = 0xbf850007;
    let mut text = String::new();
    launch(&opposite).unwrap().emit(&mut text).unwrap();
    assert!(text.contains("{ 1, 1, 48, 0, 0, 3, 0, 0, false }"));
    for (site, word) in [
        (15, 0xbf06806a),
        (16, 0xbf880007),
        (16, 0xbf860007),
        (16, 0xbf840008),
        (17, 0xf4000200),
        (22, 0xbf8c0001),
        (23, 0xbefe041e),
    ] {
        let mut bad = GUARDED;
        bad[site] = word;
        assert!(launch(&bad).is_err(), "site {site}");
    }
    let mut delayed = GUARDED;
    delayed[19] = 0xbf8cc17f;
    launch(&delayed).expect("the full wait after the second sample also drains s20");
    delayed[22] = 0xbf8c3f00;
    assert!(launch(&delayed).is_err(), "VM-only wait leaves s20 pending");
    let mut absent = GUARDED.to_vec();
    absent.drain(12..15);
    assert!(launch(&absent).is_err());
    let mut undefined = GUARDED;
    undefined[13] = 0x00820a02;
    assert!(launch(&undefined).is_err());
}

#[test]
fn sampled_computed_sampler_path() {
    let mut code = GUARDED.to_vec();
    code[16] = 0xbf840008;
    code.insert(20, 0x88101410);
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 3, 0xc0000, 0, 1]);
    let c = launch(&code).expect("guarded sampler from arm-local load");
    let (key, _) = c.entries.first_key_value().unwrap();
    let slots = &c.pixel_snapshots[key].samples;
    assert_eq!(slots.len(), 2);
    assert_eq!(slots[0], [0, 8]);
    assert_eq!(slots[1], [0, (1 << 31) | 17]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains("read_word(data, 45u"));
    assert_eq!(text.matches(".computed_sampler = true").count(), 1);
    assert_eq!(text.matches(".path_id = 1").count(), 1);
    code.swap(19, 20);
    assert!(launch(&code).is_err());
    code.swap(19, 20);
    code[16] = 0xbf840003;
    assert!(launch(&code).is_err());
}

#[test]
fn guarded_samplers_skip_frozen_binding() {
    let mut words = GUARDED[..12].to_vec();
    for _ in 0..5 {
        words.extend(&GUARDED[12..15]);
    }
    words.extend(&GUARDED[15..]);
    let c = catalog_inputs(&words, 4, [2, 2, 3, 0xc0000, 0, 1]).unwrap();
    let (_, (_, spv)) = c.entries.first_key_value().unwrap();
    let mut bindings: Vec<_> = spv
        .windows(4)
        .filter(|w| w[0] == 0x40047 && w[2] == 33 && w[3] >= 3)
        .map(|w| w[3])
        .collect();
    bindings.sort_unstable();
    assert_eq!(bindings, [3, 4, 5, 6, 7, 8]);
}

fn region(arm: &[u32]) -> Result<super::Catalog, String> {
    let code = [&GUARDED[..15], arm, &GUARDED[24..]].concat();
    catalog_inputs(&code, 4, [2, 2, 3, 0xc0000, 0, 1])
}

#[test]
fn image_region_mask_skips_are_not_wave_votes() {
    for branch in [0xbf880001, 0xbf890001] {
        region(&[0xbe9c047e, 0x7c280702, branch, 0x7e080280, 0xbefe041c])
            .expect("pure masked compare region");
    }
    for branch in [
        0xbf840001, 0xbf850001, 0xbf860001, 0xbf870001, 0xbf880001, 0xbf890001,
    ] {
        region(&[0x7c080702, 0xbe9c246a, branch, 0x7e080280, 0xbefe041c])
            .expect("equivalent empty-work skip");
    }
    for op in [0xbe940380, 0x7e180280, 0xbefe041e, 0x7c080702] {
        assert!(region(&[0xbe9c047e, 0x7c280702, 0xbf880001, op, 0xbefe041c]).is_err());
    }
    for effect in [0x7e008200, 0x7e003600] {
        assert!(region(&[0xbe9c047e, 0x7c280702, 0xbf890001, effect, 0xbefe041c]).is_err());
    }
    for effect in [[0xf4000500, 0xfa000030], [0xf0800f09, 0x00820402]] {
        assert!(
            region(&[
                0xbe9c047e, 0x7c280702, 0xbf880002, effect[0], effect[1], 0xbefe041c
            ])
            .is_err()
        );
    }
    assert!(region(&[0x7c080702, 0xbf860001, 0x7e080280]).is_err());
    assert!(region(&[0xbe9c047e, 0x7c280702, 0xbf880001, 0x7e080280, 0xbefe041a]).is_err());
}

#[test]
fn image_region_nested_diamond_and_uniform_ballot() {
    let nested = [
        0xbf068002, 0xbf840008, 0xbf068001, 0xbf850004, 0xf4000500, 0xfa000030, 0xbf8cc07f,
        0xbf820001, 0x7e080280, 0xbf820003, 0xf0800f09, 0x00820402, 0xbf8c0000,
    ];
    let c = region(&nested).expect("two-level frozen guard and image alternative");
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(text.contains("{ 1, 1, 48, 0, 0, 3, 0, 1, false, 2, 0, 0 }"));
    let mut crossed = nested;
    crossed[3] = 0xbf850007;
    assert!(region(&crossed).is_err());
    for branch in [0xbf860003, 0xbf870003] {
        region(&[
            0x7e040280, 0x7d840402, branch, 0xf0800f09, 0x00820402, 0xbf8c0000,
        ])
        .expect("uniform ballot becomes scalar draw comparison");
        assert!(
            region(&[
                0x7e040302, 0x7d840402, branch, 0xf0800f09, 0x00820402, 0xbf8c0000
            ])
            .is_err()
        );
    }
}

#[test]
fn sampled_descriptor_join_preserves_both_versions() {
    let mut arm = [
        0xbf068002, 0xbf840004, 0xf40c0200, 0xfa000040, 0xbf8cc07f, 0xbf820003, 0xf40c0200,
        0xfa000060, 0xbf8cc07f, 0xf0800f09, 0x00820402, 0xbf8c0000,
    ];
    let c = region(&arm).expect("waited image chosen at the join");
    let key = c.entries.first_key_value().unwrap().0;
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8], [12, 8], [20, 8]]);
    arm[8] = 0xbf8cc17f;
    assert!(region(&arm).is_err());
    arm[8] = 0xbf8cc07f;
    arm[5] = 0xbf820004;
    assert!(region(&arm).is_err());
}

fn guarded_diamond() -> Vec<u32> {
    let arm = |offset| {
        [
            0xf40c0200, offset, 0xbf8cc07f, 0xf0800f09, 0x00820402, 0xbf8c0000,
        ]
    };
    [
        &GUARDED[..15],
        &[
            0xbf068002, 0xbf84000b, 0xbf068102, 0xbf850008, 0xbf068002, 0xbf840006,
        ],
        &arm(0xfa000040),
        &[0xbf820006],
        &arm(0xfa000060),
        &GUARDED[24..],
    ]
    .concat()
}

#[test]
fn sampled_draw_paths_choose_guarded_descriptors() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 3, 0xc0000, 0, 1]);
    let code = guarded_diamond();
    let c = launch(&code).expect("draw path selects three-deep image");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    let plan = &c.pixel_snapshots[key];
    assert_eq!(plan.samples, [[0, 8], [12, 8], [20, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert_eq!(text.matches(".path_count = 3").count(), 2);
    assert_eq!(text.matches(".path_count = 1").count(), 1);
    for binding in 3..=5 {
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2] == 33 && w[3] == binding)
        );
    }
    if let Some(dir) = std::env::var_os("RELIFT_GUARD_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv
            .iter()
            .flat_map(|word| word.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("guard.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("guard.inc"), text.as_bytes()).unwrap();
    }
    for (site, word) in [
        (16, 0xbf86000b),
        (23, 0xbf8cc17f),
        (30, 0xbf8cc17f),
        (27, 0xbf820004),
    ] {
        let mut bad = code.clone();
        bad[site] = word;
        assert!(launch(&bad).is_err(), "site {site}");
    }
    let mut split = code;
    split[28] = 0xf4080200;
    let c = launch(&split).expect("guarded low half and unconditional high half");
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert_eq!(text.matches(".path_count = 3").count(), 2);
    assert_eq!(text.matches(".path_count = 1").count(), 1);
    assert!(text.contains(".image_sgpr = UINT32_MAX, .image_ids = &(const uint32_t[8]){ 53u, 54u, 55u, 56u, 37u, 38u, 39u, 40u }, .dimension = 1, .inline_sampler = { 8u }, .path_id = 3"), "{text}");
    split[30] = 0xbf8cc17f;
    let error = launch(&split)
        .err()
        .expect("guarded low half still pending");
    assert!(error.contains("unavailable scalar image"), "{error}");
}
#[test]
fn sampled_vote_complement_and_empty_work() {
    let launch = |arm: &[u32]| {
        let code = [
            &GUARDED[..8],
            &[0x7e140302],
            &GUARDED[8..15],
            arm,
            &GUARDED[24..],
        ]
        .concat();
        catalog_inputs(&code, 4, [0x302, 0x302, 3, 0xc0000, 0, 1])
    };
    let pair = [
        0x7c081402, 0xbe9c246a, 0xbf880001, 0x7e0802f2, 0x89fe7e1c, 0xbf880001, 0x7e080280,
        0xbefe041c,
    ];
    let c = launch(&pair).expect("vote-independent complementary arms");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    if let Some(dir) = std::env::var_os("RELIFT_VOTE_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv
            .iter()
            .flat_map(|word| word.to_le_bytes())
            .collect::<Vec<_>>();
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        relift_cache::write_if_changed(&dir.join("vote.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("vote.inc"), text.as_bytes()).unwrap();
    }
    for branch in [
        0xbf840001, 0xbf850001, 0xbf860001, 0xbf870001, 0xbf880001, 0xbf890001,
    ] {
        let mut arm = pair;
        arm[2] = branch;
        launch(&arm).expect("predicate implies vote");
    }
    for (site, word) in [
        (2, 0xbf880002),
        (3, 0xbe940380),
        (3, 0xbf8cc07f),
        (3, 0x7e008200),
        (4, 0x89fe7e1a),
        (5, 0xbf860001),
        (6, 0x7c080702),
        (7, 0xbefe041a),
    ] {
        let mut bad = pair;
        bad[site] = word;
        assert!(launch(&bad).is_err(), "vote near miss {site}");
    }
    for read in [[0xf4000500, 0xfa000030], [0xf0800f09, 0x00820402]] {
        let mut bad = pair.to_vec();
        bad.splice(2..4, [0xbf880002, read[0], read[1]]);
        assert!(launch(&bad).is_err());
    }
}

#[test]
fn sampled_vote_vector_effects() {
    for branch in [0xbf880002, 0xbf890002] {
        region(&[
            0xbe9c047e, 0x7c3c0702, branch, 0xd7460004, 0x04190102, 0xbefe041c,
        ])
        .expect("ordered or unordered compare with a decoded vector destination");
    }
    for effect in [0x7e008200, 0x7e003600, 0x7e140502, 0x50140f02, 0x7c080702] {
        for branch in [0xbf880001, 0xbf890001] {
            assert!(region(&[0xbe9c047e, 0x7c3c0702, branch, effect, 0xbefe041c]).is_err());
        }
    }
}
