use super::{images::CENTER, sampled_catalog as catalog_inputs};

fn sample(format: u32, tail: &[u32]) -> Result<super::Catalog, String> {
    let code = [&CENTER[..16], tail, &[0xbf810000]].concat();
    catalog_inputs(&code, format, [2, 2, 2, 0xc0000, 0, 1])
}

#[test]
fn sampled_center_export_masks() {
    let cases: &[(u32, u32, &[u32])] = &[
        (1, 1, &[0xf8001801, 7]),
        (9, 15, &[0xf800180f, 0x07060504]),
        (4, 3, &[0x5e100b04, 0xf8001c03, 0xff08]),
        (0x14, 0x13, &[0x5e100b04, 0xf8001403, 8, 0xf8000811, 7]),
        (
            0x44,
            0x3f,
            &[0x5e100b04, 0x5e120f06, 0xf800140f, 0x908, 0xf8000c13, 9],
        ),
    ];
    for &(format, mask, tail) in cases {
        let c = sample(format, tail).expect("sampled center export contract");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(key.colour, format);
        assert_eq!(key.requirements & 512 != 0, format > 15);
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(&format!(".shader_mask = {mask}u")));
        if let Some(dir) = std::env::var_os("RELIFT_EXPORT_SPV") {
            let dir = std::path::Path::new(&dir);
            let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
            relift_cache::write_if_changed(&dir.join(format!("{format}.spv")), &bytes).unwrap();
            relift_cache::write_if_changed(&dir.join(format!("{format}.inc")), text.as_bytes())
                .unwrap();
        }
    }
}

#[test]
fn sampled_mrt_wait_orders_sources() {
    let launch = |p: &[u32]| catalog_inputs(p, 0x14, [2, 2, 2, 0xc0000, 0, 1]);
    let mut code = CENTER[..14].to_vec();
    code.extend([
        0x7e1002ff, 0x38003c00, 0x7e1202ff, 0x3c003400, 0xbefe041e, 0xf800140f, 0x908, 0xbf8c0000,
        0xf8000811, 7, 0xbf810000,
    ]);
    let rows = launch(&code).expect("wait before second sampled target");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.sampled_masks[key], 0x1f);
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, 8]]);
    let unlinked = [
        &CENTER[..5],
        &CENTER[6..8],
        &[0x7e040280, 0x7e060280],
        &code[12..],
    ]
    .concat();
    let draw = catalog_inputs(&unlinked, 0x14, [0x320, 0x320, 2, 0xc0000, 0, 0])
        .expect("unlinked sampled MRT wait");
    let (draw_key, (_, module)) = draw.entries.first_key_value().unwrap();
    assert_eq!(draw.sampled_masks[draw_key], 0x1f);
    assert_eq!(draw.pixel_snapshots[draw_key].samples, [[0, 8]]);
    if let Some(dir) = std::env::var_os("RELIFT_EXPORT_SPV") {
        let mut text = String::new();
        draw.emit(&mut text).unwrap();
        draw.emit_indirect(&mut text).unwrap();
        let dir = std::path::Path::new(&dir);
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("wait.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("wait.inc"), text.as_bytes()).unwrap();
    }
    let mut early = code.clone();
    early[14..22].rotate_right(1);
    let reference = launch(&early).expect("wait before both sampled targets");
    assert_eq!(spv, &reference.entries.first_key_value().unwrap().1.1);
    let mut both = early.clone();
    both.insert(22, 0xbf8c0000);
    let redundant = launch(&both).expect("ready pair with an intervening wait");
    assert_eq!(spv, &redundant.entries.first_key_value().unwrap().1.1);
    let mut after_done = early;
    after_done.insert(24, 0xbf8c0000);
    assert!(launch(&after_done).is_err());
    let mut twice = code.clone();
    twice.insert(21, 0xbf8c0000);
    assert!(launch(&twice).is_err());
    let mut missing = code.clone();
    missing.remove(21);
    assert!(launch(&missing).is_err_and(|e| e.contains("VM completion")));
    for (site, word) in [
        (20, 0x904),
        (21, 0xbf8c0001),
        (21, 0xbf8c0080),
        (21, 0xbf800000),
        (21, 0x7e100280),
        (19, 0xf8001c0f),
        (22, 0xf8001811),
        (22, 0xf8001890),
        (21, 0xbf840002),
        (19, 0xf800040f),
        (22, 0xf8000011),
    ] {
        let mut bad = code.clone();
        bad[site] = word;
        assert!(launch(&bad).is_err(), "site {site} word {word:x}");
    }
}

#[test]
fn sampled_center_export_near_misses() {
    for (format, tail) in [
        (1, [0xf8001801, 255]),
        (1, [0xf8001803, 4]),
        (1, [0xf8001c01, 4]),
        (1, [0xf8001881, 4]),
        (9, [0xf800180f, 0xff060504]),
        (0x44, [0xf8001c0f, 0x504]),
    ] {
        assert!(sample(format, &tail).is_err());
    }
    for (index, word) in [
        (1, 0xf8000403),
        (1, 0xf8001c03),
        (3, 0xf8001811),
        (3, 0xf8000011),
        (3, 0xf8000801),
        (4, 255),
    ] {
        let mut bad = [0x5e100b04, 0xf8001403, 8, 0xf8000811, 7];
        bad[index] = word;
        assert!(sample(0x14, &bad).is_err());
    }
}

#[test]
fn sampled_packed_export_requires_all_lanes() {
    let raw = [0xf8001c03, 4, 0xbf810000];
    let launch = |code: &[u32]| catalog_inputs(code, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let c = sample(4, &raw[..2]).expect("completed packed source");
    let (key, _) = c.entries.first_key_value().unwrap();
    assert_eq!(c.sampled_masks[key], 3);
    let mut code = [&CENTER[..16], &raw].concat();
    code[14] = 0xbf8c0001;
    let reason = launch(&code).err().expect("vmcnt(1) before packed export");
    assert!(reason.contains("VM completion"), "{reason}");
    code[14] = CENTER[14];
    code[17] = 255;
    let reason = launch(&code).err().expect("undefined packed word");
    assert!(
        reason.contains("undefined or wave-dependent operand"),
        "{reason}"
    );
    for (prefix, expected) in [
        (
            [0xbf068000, 0xbf840001],
            "undefined or wave-dependent operand",
        ),
        ([0x7c020f04, 0xbe98246a], "image undefined helper input"),
    ] {
        let mut code = [
            &CENTER[..15],
            &prefix,
            &[0x7e100304, CENTER[15], raw[0], 8, raw[2]],
        ]
        .concat();
        let reason = launch(&code)
            .err()
            .expect("partial packed write before restore");
        assert!(reason.contains(expected), "{prefix:x?}: {reason}");
        code.insert(15, 0x7e100307);
        launch(&code).expect("v8 initialized from v7 before the partial write");
    }
}

#[test]
fn sampled_center_export_eight_targets() {
    let format = 0x44914941;
    let tail = [
        0x5e100b04, 0x5e120f06, 0xf800147f, 0x00000809, 0xf800043f, 0x00000908, 0xf8000001,
        0x00000004, 0xf8000041, 0x00000005, 0xf8000463, 0x00000008, 0xf8000413, 0x00000009,
        0xf800005f, 0x05040504, 0xf800082f, 0x04050607,
    ];
    let c = sample(format, &tail).expect("eight mixed sampled targets");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.colour, format);
    assert_ne!(key.requirements & 512, 0);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 4092722993u"));
    if let Some(dir) = std::env::var_os("RELIFT_EXPORT_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
        relift_cache::write_if_changed(&dir.join(format!("{format}.spv")), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join(format!("{format}.inc")), text.as_bytes())
            .unwrap();
    }
    for (index, word) in [
        (2, 0xf800047f),
        (4, 0xf800047f),
        (6, 0xf8000081),
        (8, 0xf8000841),
        (10, 0xf8001463),
        (14, 0xf800045f),
        (15, 0xff040504),
        (16, 0xf800002f),
    ] {
        let mut bad = tail;
        bad[index] = word;
        assert!(sample(format, &bad).is_err(), "word {index}");
    }
    let mut raw = tail;
    raw[13] = 4;
    let raw_catalog = sample(format, &raw).expect("packed bits in a completed image word");
    assert_ne!(super::sampled_words(&raw_catalog), spv.as_slice());
    raw[13] = 255;
    let reason = sample(format, &raw)
        .err()
        .expect("undefined packed MRT word");
    assert!(
        reason.contains("undefined or wave-dependent operand"),
        "{reason}"
    );
    assert!(sample(format & !0xf0, &tail).is_err());
}

#[test]
fn mixed_targets_with_position_inputs() {
    let tail = [0xf8001011, 7, 0xf8000c03, 8, 0xbf810000];
    let code = [&CENTER[..17], &tail].concat();
    let launch = |ena, addr| catalog_inputs(&code, 0x14, [ena, addr, 2, 0xc0000, 0, 1]);
    let c = launch(0x302, 0x302).expect("position and sampled mixed targets");
    let (key, _) = c.entries.first_key_value().unwrap();
    assert_eq!(key.inputs, 0x302);
    assert_eq!(c.sampled_masks[key], 0x13);
    assert!(launch(0x302, 2).is_err());
}

#[test]
fn sampled_mrt_empty_exit() {
    let tail = [
        0x7c020b04, 0x8a9e6a1e, 0xbf84000a, 0xbefe041e, 0x5e100b04, 0x5e120f06, 0xf8001423,
        0x00000009, 0xf8000011, 0x00000004, 0xf8000c0f, 0x00000908, 0xbf810000, 0xbefe0480,
        0xf8001c00, 0x00000000, 0xbf810000,
    ];
    let launch = |suffix: &[u32]| {
        let code = [&CENTER[..15], suffix].concat();
        catalog_inputs(&code, 0x414, [2, 2, 2, 0xc0000, 0, 1])
    };
    let c = launch(&tail).expect("mixed targets after a proven empty exit");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements & (16384 | 512), 16384 | 512);
    assert_eq!(c.sampled_masks[key], 0x31f);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".shader_mask = 799u"));
    if let Some(dir) = std::env::var_os("RELIFT_EXPORT_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
        relift_cache::write_if_changed(&dir.join("1044.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("1044.inc"), text.as_bytes()).unwrap();
    }
    for (index, word) in [
        (2, 0xbf84000b),
        (6, 0xf8000423),
        (8, 0xf8000811),
        (10, 0xf800040f),
        (13, 0xbf800000),
        (14, 0xf8000c00),
        (14, 0xf8001400),
        (14, 0xf8001c03),
    ] {
        let mut bad = tail;
        bad[index] = word;
        assert!(launch(&bad).is_err(), "word {index}");
    }
}
