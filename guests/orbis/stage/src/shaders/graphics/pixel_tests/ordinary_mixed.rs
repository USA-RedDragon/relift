use super::catalog_inputs;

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
