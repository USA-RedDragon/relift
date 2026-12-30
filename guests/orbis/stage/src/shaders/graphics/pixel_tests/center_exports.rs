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
fn sampled_center_export_near_misses() {
    for (format, tail) in [
        (1, [0xf8001801, 255]),
        (1, [0xf8001803, 4]),
        (1, [0xf8001c01, 4]),
        (1, [0xf8001881, 4]),
        (9, [0xf800180f, 0xff060504]),
        (4, [0xf8001c03, 4]),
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
        (13, 4),
        (14, 0xf800045f),
        (15, 0xff040504),
        (16, 0xf800002f),
    ] {
        let mut bad = tail;
        bad[index] = word;
        assert!(sample(format, &bad).is_err(), "word {index}");
    }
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
