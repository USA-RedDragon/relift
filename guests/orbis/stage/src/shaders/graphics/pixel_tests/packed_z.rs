use super::{catalog_inputs, catalog_inputs_with_bary, catalog_z, sampled_words};

#[test]
fn compact_z_uses_only_frag_coord_and_both_export_orders() {
    let launch = [0x402, 0x402, 0, 0xc0000, 0, 0];
    let words = [
        0xd52f0003,
        258 | (242 << 9),
        0x7e0802ff,
        0x38003400,
        0xf8001c0f,
        0x0403,
        0xbf810000,
    ];
    let run = |p: &[u32]| catalog_inputs(p, 4, launch);
    for (slot, order) in [0x0403, 0x0304].into_iter().enumerate() {
        let mut p = words;
        p[5] = order;
        let mut c = run(&p).expect("compact position Z pack");
        let k = c.entries.keys().next().unwrap();
        assert_eq!((k.requirements, k.inputs, k.colour), (1, 0x402, 4));
        let mut module = &sampled_words(&c)[5..];
        let mut builtins = Vec::new();
        while let Some(&header) = module.first() {
            let n = (header >> 16) as usize;
            assert_ne!(n, 0);
            let (instruction, rest) = module.split_at(n);
            if let [0x40047, _, 11, builtin] = instruction {
                builtins.push(*builtin);
            }
            module = rest;
        }
        assert_eq!(builtins, [15]);
        let vs: [u32; 15] = [
            0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff,
            0xffc00000, 0x3a0202f3, 0x3a0404f3, 0x7e060200, 0x7e0802f2, 0xf80008cf, 0x04030201,
            0xbf810000,
        ];
        c.vertex(
            &[(0x48, 0), (0x49, 0), (0x4a, 0xc0000), (0x4b, 2)].into(),
            &[(0x1b1, 128), (0x1c3, 4), (0x207, 0)].into(),
            0x200,
            &vs.into_iter()
                .flat_map(u32::to_le_bytes)
                .collect::<Vec<_>>(),
        )
        .unwrap();
        if let Some(dir) = std::env::var_os("RELIFT_PACKED_Z_FIXTURE") {
            let mut text = String::new();
            c.emit(&mut text).unwrap();
            let path = std::path::Path::new(&dir).join(format!("packed_z{slot}.inc"));
            relift_cache::write_if_changed(&path, text.as_bytes()).unwrap();
        }
    }
    for (at, value) in [
        (0, 2),
        (1, 2),
        (0, 0x702),
        (1, 0x702),
        (3, 0xc1000),
        (4, 1 << 16),
        (5, 1),
    ] {
        let mut bad = launch;
        bad[at] = value;
        assert!(
            catalog_inputs(&words, 4, bad).is_err(),
            "field {at}={value}"
        );
    }
    assert!(catalog_inputs_with_bary(&words, 4, launch, 0x1b9).is_err());
    assert!(catalog_z(&words, 4, launch, 1).is_err());
    for (at, value) in [
        (0, 0xd52f0103),
        (1, 257 | (242 << 9)),
        (1, 258 | (106 << 9)),
        (1, 258 | (242 << 9) | (1 << 29)),
        (4, 0xf8001c03),
        (4, 0xf8000c0f),
        (5, 0x0503),
        (5, 0x0303),
    ] {
        let mut bad = words;
        bad[at] = value;
        assert!(run(&bad).is_err(), "word {at}={value}");
    }
    for (at, mov) in [(0, 0x7e040280), (2, 0x7e060280)] {
        let mut bad = words.to_vec();
        bad.insert(at, mov);
        assert!(run(&bad).is_err(), "clobber at {at}");
    }
}
