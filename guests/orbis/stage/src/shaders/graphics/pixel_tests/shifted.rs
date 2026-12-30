use super::catalog;

#[test]
fn shifted_perspective_fp16() {
    let mut words = [
        0xbefc0305, 0x8f088104, 0xc8080000, 0xc8090001, 0x7e060208, 0x5e080702, 0x5e0a0503,
        0xf8001c0f, 0x0504, 0xbf810000,
    ];
    for users in [5, 6] {
        words[0] = 0xbefc0300 | users;
        let c = catalog(&words, 4, 2, 2, users).unwrap();
        let mut vcc = words;
        vcc[1] = 0x8f6a8104;
        vcc[4] = 0x7e06026a;
        catalog(&vcc, 4, 2, 2, users).unwrap();
        vcc[4] = 0x7e06026b;
        assert!(catalog(&vcc, 4, 2, 2, users).is_err());
        assert_eq!(c.entries.first_key_value().unwrap().0.requirements, 256);
        for (k, w) in [
            (1, 0x8f088107),
            (1, 0x8f048104),
            (1, 0x8f008104 | users << 16),
            (4, 0x7e060209),
            (7, 0xf800180f),
            (8, 0x0304),
        ] {
            let mut bad = words;
            bad[k] = w;
            assert!(catalog(&bad, 4, 2, 2, users).is_err());
        }
    }
}

#[test]
fn shifted_dense_buffered_sampler() {
    let words = [
        0xbefc0305, 0x8f6a8504, 0xf4100600, 0xd4000000, 0xf4080401, 0xfa000000, 0xbe8e047e,
        0xbefe0a7e, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xc8100400, 0xc8110401,
        0xbf8cc07f, 0xf4280a08, 0xfa000000, 0xbf8cc07f, 0xf0800f08, 0x01460802, 0xbf8c3f70,
        0xbefe040e, 0x5e001308, 0x5e02170a, 0xf8001c0f, 0xffff0100, 0xbf810000,
    ];
    let build = |w: &[u32]| super::catalog_inputs(w, 4, [2, 2, 5, 0xc0000, 0, 2]);
    let mut compare = words.to_vec();
    compare.splice(21..21, [0x7c021308, 0x02101508]);
    build(&compare).unwrap();
    compare.swap(20, 21);
    assert!(build(&compare).is_err());
    compare.swap(20, 21);
    compare[6] = 0xbeea047e;
    compare[23] = 0xbefe046a;
    assert!(build(&compare).is_err());
    let mut mad = words.to_vec();
    mad.splice(21..21, [0xd5410008, 0x03ca10f0]);
    build(&mad).unwrap();
    mad[22] = 0x03ca30f0;
    assert!(build(&mad).is_err());
    let rows = build(&words).unwrap();
    let mut c = String::new();
    rows.emit_indirect(&mut c).unwrap();
    rows.emit(&mut c).unwrap();
    assert!(c.contains(".version = 7, .load_count = 1"));
    assert!(c.contains(".param_channels = { 19u,"));
    for k in [1, 6, 7, 12, 14, 17, 20, 21] {
        let mut bad = words;
        bad[k] = 0xbf800000;
        assert!(build(&bad).is_err(), "{k}");
    }
}
