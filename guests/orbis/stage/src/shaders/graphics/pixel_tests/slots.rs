use super::catalog_inputs;

fn padding(mut extra: u32) -> Vec<u32> {
    let mut code = Vec::new();
    while extra != 0 {
        let shift = extra.ilog2().min(4);
        code.extend([0xf4000800 | (shift << 18), 0xfa000000, 0xbf8cc07f]);
        extra -= 1 << shift;
    }
    code
}

fn material(sites: u32, extra: u32) -> Vec<u32> {
    let mut code = padding(extra);
    code.extend([
        0xbefc0302, 0xbe9e047e, 0xbefe0a7e, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101,
        0x7e140280,
    ]);
    for slot in 0..sites {
        code.extend([
            0xf4100200,
            0xfa000000 | (slot << 6),
            0xbf8cc07f,
            0xf0800f09,
            0x00820402,
            0xbf8c0000,
            0x0614090a,
        ]);
    }
    code.extend([
        0xbefe041e, 0x5e100b0a, 0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
    ]);
    code
}

#[test]
fn structured_material_images() {
    let launch =
        |sites, extra| catalog_inputs(&material(sites, extra), 4, [2, 2, 2, 0xc0000, 0, 1]);
    for sites in [5, 8, 32, 4] {
        let c = launch(sites, 0).expect("structured material image capacity");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        let plan = &c.pixel_snapshots[key];
        assert_eq!(plan.word_count(), sites * 16);
        let expected: Vec<_> = (0..sites).map(|i| [16 * i, 16 * i + 8]).collect();
        assert_eq!(plan.samples, expected);
        let mut bindings: Vec<_> = spv
            .windows(4)
            .filter(|w| w[0] == 0x40047 && w[2] == 33 && w[3] >= 3)
            .map(|w| w[3])
            .collect();
        bindings.sort_unstable();
        assert_eq!(bindings, (3..=sites + 3).collect::<Vec<_>>());
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert_eq!(text.contains(".version = 8"), sites > 4);
        assert_eq!(text.contains(".version = 7"), sites == 4);
        if let Some(dir) = std::env::var_os("RELIFT_MATERIAL_SPV") {
            let dir = std::path::Path::new(&dir);
            let bytes: Vec<_> = spv.iter().flat_map(|w| w.to_le_bytes()).collect();
            relift_cache::write_if_changed(&dir.join(format!("slots{sites}.spv")), &bytes).unwrap();
            relift_cache::write_if_changed(&dir.join(format!("slots{sites}.inc")), text.as_bytes())
                .unwrap();
        }
    }
    assert!(launch(33, 0).is_err_and(|e| e.contains("structured snapshot image limit")));
}

#[test]
fn structured_material_words() {
    let launch = |size| catalog_inputs(&material(1, size - 16), 4, [2, 2, 2, 0xc0000, 0, 1]);
    for size in [129, 128, 1024] {
        let c = launch(size).expect("structured material word capacity");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        let plan = &c.pixel_snapshots[key];
        assert_eq!(plan.word_count(), size);
        assert_eq!(plan.samples, [[size - 16, size - 8]]);
        assert_eq!(plan.extended(), size > 128);
        assert!(spv.windows(4).any(|arr| {
            arr[0] == 0x4001c
                && spv
                    .windows(4)
                    .any(|w| w[0] == 0x4002b && w[2] == arr[3] && w[3] == size)
        }));
    }
    assert!(launch(1025).is_err_and(|e| e.contains("structured snapshot word limit")));
    for size in [129, 1024, 1025] {
        let mut words = padding(size - 6);
        words.extend([
            0xf4040100, 0xfa000000, 0xbf8cc07f, 0xf4080002, 0xfa000000, 0xbf8cc07f, 0xd52f0000,
            0x00000200, 0xd52f0001, 0x00000602, 0xf8001c0f, 0x00000100, 0xbf810000,
        ]);
        let result = catalog_inputs(&words, 4, [0, 0, 2, 0xc0000, 0, 0]);
        if size == 1025 {
            assert!(result.is_err_and(|e| e.contains("structured snapshot word limit")));
            continue;
        }
        let c = result.expect("structured scalar-only capacity");
        let mut text = String::new();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(&format!(".version = 8, .shadow_words = {size}, .load_count = 0")));
        assert!(!text.contains(".extended_samples"));
    }
}
