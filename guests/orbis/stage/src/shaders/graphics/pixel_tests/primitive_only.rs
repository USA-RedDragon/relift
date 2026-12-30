use super::sampled_catalog;

#[test]
fn primitive_without_user_data() {
    let code = [
        0x7e080280, 0xbefc0300, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0x7e0a02f2,
        0x5e0c0702, 0x5e0e0b04, 0xf8001c0f, 0x0706, 0xbf810000,
    ];
    let launch = |p: &[u32], count| sampled_catalog(p, 4, [2, 2, 0, 0xc0000, 0, count]);
    let c = launch(&code, 1).expect("center arithmetic without user data");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, (1 << 30) | (1 << 19) | 8192 | 256);
    assert_eq!(c.arithmetic_channels[&key.code], [3, 0, 0, 0]);
    assert!(c.pixel_snapshots.is_empty());
    assert!(!spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [33, 7]));
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(c.emit_indirect(&mut text).unwrap().is_empty());
    if let Some(dir) = std::env::var_os("RELIFT_PRIMITIVE_ONLY") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("pure.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("pure.inc"), text.as_bytes()).unwrap();
    }
    for neg in 1..=3 {
        let mut mac = code.to_vec();
        mac.splice(7..7, [0xd51f8004, (neg << 29) | 0x20af5]);
        let c = launch(&mac, 1).expect("negated MAC without resources");
        assert!(c.pixel_snapshots.is_empty());
        if let Some(dir) = std::env::var_os("RELIFT_PRIMITIVE_ONLY") {
            let dir = std::path::Path::new(&dir);
            let mut text = String::new();
            c.emit(&mut text).unwrap();
            let (_, (_, spv)) = c.entries.first_key_value().unwrap();
            let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
            relift_cache::write_if_changed(&dir.join(format!("mac{neg}.spv")), &bytes).unwrap();
            relift_cache::write_if_changed(&dir.join(format!("mac{neg}.inc")), text.as_bytes())
                .unwrap();
        }
    }
    for (k, word) in [(0, 0x7e080201), (1, 0xbefc0301), (4, 0xc8090101)] {
        let mut bad = code;
        bad[k] = word;
        assert!(launch(&bad, 1).is_err(), "word {k}");
    }
    assert!(
        super::catalog_inputs_full(&code, 4, [2, 2, 0, 0xc0000, 0, 1], 0x1b8, 1)
            .err()
            .unwrap()
            .contains("resource-free arithmetic requires linked center color")
    );
    assert!(launch(&code, 0).is_err());
    assert!(launch(&code, 2).is_err());
    let mut load = code.to_vec();
    load.splice(0..0, [0xf4080200, 0xfa000000, 0xbf8cc07f]);
    assert!(
        launch(&load, 1)
            .err()
            .unwrap()
            .contains("zero users require resource-free arithmetic")
    );
    for users in [1, 33] {
        assert!(
            sampled_catalog(&code, 4, [2, 2, users, 0xc0000, 0, 1])
                .err()
                .unwrap()
                .ends_with("image: users")
        );
    }
}
