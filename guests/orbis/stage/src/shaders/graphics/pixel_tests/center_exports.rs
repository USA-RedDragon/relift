use super::{catalog_inputs, images::CENTER};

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
