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
