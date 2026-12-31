use super::sampled_catalog;

const SCALAR: [u32; 17] = [
    0xf4080100, 0xfa000000, 0xbf8cc07f, 0xbefc0302, 0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101,
    0x7e080204, 0x7e0a0205, 0x7e0c0206, 0x7e0e0207, 0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908,
    0xbf810000,
];

#[test]
fn scalar_material_no_texture() {
    let launch =
        |p: &[u32], format, count| sampled_catalog(p, format, [2, 2, 2, 0xc0000, 0, count]);
    assert!(launch(&SCALAR, 5, 1).is_err_and(|e| e.contains("SPI_SHADER_COL_FORMAT")));
    let mut mrt = SCALAR[..14].to_vec();
    mrt.extend([0xf800140f, 0x908, 0xf8000811, 7, 0xbf810000]);
    let rows = launch(&mrt, 0x14, 1).expect("scalar material without image bindings");
    let (key, (_, spv)) = rows.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, (1 << 30) | (1 << 19) | 8192 | 512 | 256);
    assert_eq!(rows.sampled_masks[key], 0x1f);
    assert_eq!(rows.arithmetic_channels[&key.code], [3, 0, 0, 0]);
    assert!(rows.pixel_snapshots[key].samples.is_empty());
    assert_eq!(rows.pixel_snapshots[key].word_count(), 4);
    assert!(spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [33, 7]));
    let mut text = String::new();
    rows.emit(&mut text).unwrap();
    assert!(rows.emit_indirect(&mut text).unwrap().is_empty());
    assert!(text.contains(".pixel_load_count = 1"));
    assert!(text.contains(".shader_mask = 31"));
    if let Some(dir) = std::env::var_os("RELIFT_SCALAR_MATERIAL") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("scalar.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("scalar.inc"), text.as_bytes()).unwrap();
    }
    for (k, word) in [
        (2, 0xbf800000),
        (8, 0x7e080208),
        (14, 0xf8001c0f),
        (16, 0xf8000801),
    ] {
        let mut bad = mrt.clone();
        bad[k] = word;
        let why = launch(&bad, 0x14, 1).err().expect("scalar near miss");
        match k {
            2 => assert!(why.contains("pixel snapshot incomplete"), "{why}"),
            8 => assert!(why.contains("undefined or wave-dependent operand"), "{why}"),
            _ => (),
        }
    }
    assert!(launch(&mrt, 0x14, 0).is_err());
    assert!(launch(&mrt, 0x14, 2).is_err());
    assert!(launch(&mrt, 4, 1).is_err());
}
