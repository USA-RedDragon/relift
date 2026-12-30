use super::catalog_inputs;

#[test]
fn ordinary_mixed_clamped_comparisons() {
    let words = [
        0xbefc030b, 0xc8080000, 0xc80e0402, 0xc8090001, 0xc8100800, 0xc8110801, 0x7e0a02f3,
        0x100c08f9, 0x16062605, 0x7c020d06, 0x020e0b06, 0x7c060d07, 0x02080f05, 0xd5418004,
        0x03c208f0, 0xf800180f, 0x02040302, 0xbf810000,
    ];
    let build = |w: &[u32], mode| catalog_inputs(w, 9, [2, 2, 11, mode, 1 << 24, 3]);
    let mut extended = words.to_vec();
    extended.splice(
        12..13,
        [
            0x02080ef9, 0x06160605, 0x200808f9, 0x06862680, 0x060808f9, 0x06862680, 0x420808f2, 0,
        ],
    );
    build(&extended, 0xc0000).unwrap();
    let mut scalar = extended.clone();
    scalar[8] = 0x06062605;
    scalar[12] = 0x020800f9;
    scalar[13] = 0x86860601;
    build(&scalar, 0xc0000).unwrap();
    scalar[12] = 0x020816f9;
    assert!(build(&scalar, 0xc0000).is_err());
    for (k, word) in [
        (13, 0x06160608),
        (13, 0x06060e05),
        (13, 0x060e0605),
        (15, 0x06066604),
        (17, 0x0686260c),
        (18, 0x420810f2),
    ] {
        let mut bad = extended.clone();
        bad[k] = word;
        assert!(build(&bad, 0xc0000).is_err(), "{k} {word:x}");
    }
    let off = build(&words, 0xc0000).unwrap();
    let on = build(&words, 0x2c0000).unwrap();
    let (key, (_, a)) = off.entries.first_key_value().unwrap();
    let (other, (_, b)) = on.entries.first_key_value().unwrap();
    assert_ne!(key.requirements & 8192, 0);
    assert_eq!(key.mode ^ other.mode, 1 << 21);
    assert_ne!(a, b);
    for (k, word) in [
        (8, 0x16052605),
        (8, 0x16066605),
        (8, 0x06063605),
        (8, 0x36062605),
        (8, 0x1686260b),
        (9, 0x7c020d08),
        (9, 0x7c040d06),
        (9, 0xbf800000),
        (13, 0xd5418104),
        (14, 0x23c208f0),
        (14, 0x0bc208f0),
    ] {
        let mut bad = words;
        bad[k] = word;
        assert!(build(&bad, 0xc0000).is_err(), "{k} {word:x}");
    }
}

#[test]
fn ordinary_mixed_reuses_center_and_waited_vcc_words() {
    let words = [
        0xbefc030b, 0xf4080400, 0xfa000000, 0xc8080000, 0xc8090001, 0xc80c0800, 0xc8020402,
        0xc80d0801, 0xbf8cc07f, 0x816b8104, 0xf4201a88, 0xfa000000, 0xbf8cc07f, 0x996a6a6b,
        0x7e08026a, 0xf800180f, 0x04030002, 0xbf810000,
    ];
    let build = |w: &[u32]| catalog_inputs(w, 9, [2, 2, 11, 0xc0000, 0, 3]);
    let mut compared = words.to_vec();
    compared.insert(9, 0x7c020702);
    compared.splice(16..16, [0x7e045d02, 0x7e065503]);
    let catalog = build(&compared).unwrap();
    let mut rows = String::new();
    catalog.emit(&mut rows).unwrap();
    assert!(rows.contains(".flat_params = 2u"));
    assert!(rows.contains(".logexp_abi = 2"));
    assert!(rows.contains(".pixel_load_count = 2"));
    let mut early = words;
    early.swap(5, 6);
    assert!(build(&early).is_err_and(|e| e.contains("overwritten I")));
    let mut late = words;
    late[6] = 0xc8060402;
    assert!(build(&late).is_err_and(|e| e.contains("overwritten J")));
    late.swap(6, 7);
    late[16] = 0x04030102;
    build(&late).unwrap();
    for (index, word) in [
        (6, 0xc8020401),
        (9, 0x817c8104),
        (9, 0x817e8104),
        (10, 0xf4201f08),
        (10, 0xf4201f88),
        (12, 0xbf800000),
        (13, 0x996a696b),
    ] {
        let mut bad = words;
        bad[index] = word;
        assert!(build(&bad).is_err(), "word {index}: {word:x}");
    }
    let mut pending = words;
    pending.swap(12, 13);
    assert!(build(&pending).is_err());
    let mut stale = words.to_vec();
    stale.splice(13..15, [0x02080702]);
    stale.insert(10, 0x7c020702);
    assert!(build(&stale).is_err_and(|e| e.contains("defined VCC")));
    stale[11] = 0xf4201ac8;
    assert!(build(&stale).is_err_and(|e| e.contains("defined VCC")));
    stale.insert(14, 0x7c020702);
    stale[15] = 0x7e08026b;
    assert!(build(&stale).is_err_and(|e| e.contains("unavailable scalar")));
    stale.remove(14);
    stale.remove(10);
    build(&stale).unwrap();
    stale.swap(12, 13);
    assert!(build(&stale).is_err_and(|e| e.contains("unavailable scalar")));
    if let Some(path) = std::env::var_os("RELIFT_MIXED_CENTER_SPV") {
        let (_, (_, module)) = catalog.entries.first_key_value().unwrap();
        let bytes: Vec<_> = module.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(std::path::Path::new(&path), &bytes).unwrap();
    }
}

#[test]
fn ordinary_mixed_three_locations() {
    let words = [
        0xbefc030b, 0xc8080000, 0xc80e0402, 0xc8090001, 0xc8100800, 0xc8110801, 0xf800180f,
        0x02040302, 0xbf810000,
    ];
    let build = |w: &[u32], n| catalog_inputs(w, 9, [2, 2, 11, 0xc0000, 1 << 24, n]);
    let mut sdwa = words.to_vec();
    sdwa.splice(6..6, [0x100806f9, 0x06160602]);
    build(&sdwa, 3).unwrap();
    for second in [0x06160605, 0x06150602, 0x06160e02, 0x06162602, 0x0696060c] {
        sdwa[7] = second;
        assert!(build(&sdwa, 3).is_err());
    }
    let catalog = build(&words, 3).unwrap();
    let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 256 | 0x20000 | (3 << 19) | (2 << 24));
    let flat = spv
        .windows(4)
        .find(|w| w[0] == 0x40047 && w[2..] == [30, 1])
        .unwrap()[1];
    assert!(spv.windows(3).any(|w| w == [0x30047, flat, 14]));
    let mut rows = String::new();
    catalog.emit(&mut rows).unwrap();
    assert!(rows.contains(".flat_params = 2u"));
    assert!(rows.contains(".param_channels = { 273u,"));
    assert!(build(&words, 2).is_err());
    for (k, w) in [
        (0, 0xbefc030a),
        (2, 0xc80e0002),
        (2, 0xc80e0401),
        (2, 0xc8060402),
        (5, 0xc8110901),
        (7, 0x02050302),
    ] {
        let mut bad = words;
        bad[k] = w;
        assert!(build(&bad, 3).is_err());
    }
}

#[test]
fn ordinary_mixed_waited_buffer() {
    let words = [
        0xbefc030b, 0xf4080400, 0xfa000000, 0xc8080000, 0xc8090001, 0xc80c0400, 0xc80d0401,
        0xc8120802, 0xbf8cc07f, 0xf4200508, 0xfa000000, 0xbf8cc07f, 0x7e0a0214, 0xf800180f,
        0x05040302, 0xbf810000,
    ];
    let build = |w: &[u32]| catalog_inputs(w, 9, [2, 2, 11, 0xc0000, 0, 3]);
    let catalog = build(&words).unwrap();
    let mut rows = String::new();
    catalog.emit(&mut rows).unwrap();
    assert!(rows.contains(".flat_params = 4u"));
    assert!(rows.contains(".pixel_load_count = 2"));
    for k in [8, 11, 12] {
        let mut bad = words;
        bad[k] = 0xbf800000;
        assert!(build(&bad).is_err());
    }
}
