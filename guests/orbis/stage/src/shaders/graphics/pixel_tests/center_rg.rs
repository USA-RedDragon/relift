use super::catalog_inputs;

#[test]
fn linked_rg_consumes_only_complete_center_values() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 0, 0xc0000, 0, 1]);
    let p = [
        0xbefc0300, 0xc8080000, 0xc8000100, 0xc8090001, 0xc8010101, 0x5e000102, 0xf8001c03, 0xff00,
        0xbf810000,
    ];
    let c = launch(&p).expect("linked center RG pair");
    let k = c.entries.keys().next().unwrap();
    assert_eq!(k.requirements, 256);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 3u"));
    for (at, value) in [
        (0, 0xbefc0301),
        (1, 0xc8000000),
        (2, 0xc8040100),
        (3, 0xc8090101),
        (4, 0xc8010001),
        (5, 0x5e000103),
        (5, 0x5e000302),
        (6, 0xf8001c01),
        (6, 0xf8000c03),
        (7, 2),
    ] {
        let mut bad = p;
        bad[at] = value;
        assert!(launch(&bad).is_err(), "{at} {value:x}");
    }
    let mut neg = p.to_vec();
    neg.splice(5..6, [0xd52f0000, 256 | (256 << 9) | (1 << 29)]);
    let mut user = neg.clone();
    user[0] |= 2;
    assert!(catalog_inputs(&user, 4, [2, 2, 2, 0x2c0000, 1 << 24, 1]).is_ok());
    for (at, bit) in [(5, 8), (5, 15), (6, 8), (6, 17), (6, 18), (6, 30)] {
        let mut bad = neg.clone();
        bad[at] ^= 1 << bit;
        assert!(launch(&bad).is_err(), "modified pack {at} {bit}");
    }
    for (slot, program) in [p.as_slice(), neg.as_slice()].into_iter().enumerate() {
        let mut rows = launch(program).expect("linked center RG output");
        let vs: [u32; 19] = [
            0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff,
            0xffc00000, 0x3a0202f3, 0x3a0404f3, 0x7e060280, 0x7e0802f2, 0x7e0a0200, 0x7e0c0201,
            0xf80008cf, 0x04030201, 0xf8000203, 0x0605, 0xbf810000,
        ];
        rows.vertex(
            &[(0x48, 0), (0x49, 0), (0x4a, 0xc0000), (0x4b, 4)].into(),
            &[(0x1b1, 0), (0x1c3, 4), (0x207, 0)].into(),
            0x200,
            &vs.into_iter()
                .flat_map(u32::to_le_bytes)
                .collect::<Vec<_>>(),
        )
        .unwrap();
        if let Some(dir) = std::env::var_os("RELIFT_CENTER_RG_FIXTURE") {
            let mut text = String::new();
            rows.emit(&mut text).unwrap();
            let path = std::path::Path::new(&dir).join(format!("center_rg{slot}.inc"));
            relift_cache::write_if_changed(&path, text.as_bytes()).unwrap();
        }
    }
    let former = [
        0xbefc0300, 0xc8000200, 0xc8010201, 0xf8001801, 0, 0xbf810000,
    ];
    let prior = catalog_inputs(&former, 1, [2, 2, 0, 0xc0000, 0, 1]).unwrap();
    assert_eq!(prior.entries.keys().next().unwrap().requirements, 256 | 128);
    let mut emitted = String::new();
    prior.emit(&mut emitted).unwrap();
    assert!(!emitted.contains(".shader_mask ="));
    let mut early = p;
    early.swap(4, 5);
    assert!(launch(&early).is_err());
}
