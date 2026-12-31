use super::{CENTER, capture, catalog_inputs};

#[test]
fn sampled_unorm16_material() {
    let launch = |w: &[u32], fmt| catalog_inputs(w, fmt, [2, 2, 2, 0xc0000, 0, 1]);
    let mut code = CENTER.to_vec();
    code.insert(5, 0x88108110);
    code[17] = 0x7e10_0304;
    code[18] = 0x7e12_0305;
    let catalog = launch(&code, 5).expect("full packed UNORM16 material");
    let (key, (_, module)) = catalog.entries.first_key_value().unwrap();
    assert_eq!(key.colour, 5);
    assert_eq!(catalog.sampled_masks[key], 15);
    assert_eq!(catalog.pixel_snapshots[key].samples, [[0, (1 << 31) | 11]]);
    let mut text = String::new();
    catalog.emit(&mut text).unwrap();
    catalog.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 15u"));
    assert!(text.contains(".computed_sampler = true"));
    assert!(module.contains(&65535f32.to_bits()));
    capture(2851, module, &text);
    let half = launch(&code, 4).unwrap();
    assert_ne!(module, &half.entries.first_key_value().unwrap().1.1);
    for bad in [0xf8001c03, 0xf800180f, 0xf8001c1f, 0xf8000c0f, 0xf800140f] {
        let mut invalid = code.clone();
        invalid[19] = bad;
        assert!(launch(&invalid, 5).is_err());
    }
    for format in [6, 7, 8, 0x45] {
        assert!(launch(&code, format).is_err());
    }
    code[20] = 0x0000ff08;
    assert!(launch(&code, 5).is_err());
    for (id, rg, ba) in [
        (2852, 0xffff0000, 0xbabe1234),
        (2853, 0x00008001, 0x4321ffff),
        (2854, 0x7ffeffff, 0x00003456),
        (2855, 0x0102fe00, 0xffff0000),
    ] {
        let words = [
            &CENTER[..5],
            &CENTER[6..8],
            &[0x7c0804ff, 0x41700000, 0x8a9e6a1e, 0x7e040280, 0x7e060280],
            &CENTER[12..15],
            &[
                0x8a9e6a1e, 0xbf840008, 0xbefe041e, 0x7e1002ff, rg, 0x7e1202ff, ba,
            ],
            &CENTER[18..],
            &[0xf8001890, 0, 0xbf810000],
        ]
        .concat();
        let rows = catalog_inputs(&words, 5, [0x320, 0x320, 2, 0xc0000, 0, 0])
            .expect("position discard with packed UNORM16 output");
        let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
        assert_ne!(key.requirements & 16384, 0);
        assert_eq!(rows.sampled_masks[key], 15);
        assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        rows.emit(&mut text).unwrap();
        rows.emit_indirect(&mut text).unwrap();
        capture(id, spv, &text);
    }
}
