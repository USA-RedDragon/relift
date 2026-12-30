use super::sampled_catalog as catalog_inputs;

mod viewdims;

const CENTER: [u32; 21] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbefc0302, 0xbe9e047e, 0xbefe0a7e,
    0xc8080000, 0xc80c0100, 0xc8090001, 0xc80d0101, 0xf09c0f08, 0x00820402, 0xbf8c0000, 0xbefe041e,
    0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
];

#[test]
fn sampled_loop_keeps_one_frozen_binding() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut words = [
        &CENTER[..12],
        &[0xbe86_0385],
        &CENTER[12..15],
        &[0x0604_04f2, 0x8086_8106, 0xbf07_8206, 0xbf85_fff9],
        &CENTER[15..],
    ]
    .concat();
    let catalog = launch(&words).expect("sampled loop with proved progress");
    let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
    assert_eq!(catalog.pixel_snapshots[key].samples, [[0, 8]]);
    assert!(spv.contains(&0x400f6));
    if let Some(dir) = std::env::var_os("RELIFT_GENIMAGE_DIR") {
        let path = std::path::Path::new(&dir).join("loop.spv");
        let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
    let mut loaded = words.clone();
    loaded[..8].rotate_right(3);
    loaded[18] = 0xbf08_0806;
    launch(&loaded).expect("descending bound from a waited frozen scalar");
    words[17] = 0x8086_8006;
    assert!(launch(&words).is_err_and(|e| e.contains("progress")));
}

#[test]
fn sampled_loop_reuses_only_unconditional_invariant_loads() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut words = [
        &CENTER[5..12],
        &[0xbe86_0385],
        &CENTER[..5],
        &CENTER[12..15],
        &[0x0604_04f2, 0x8086_8106, 0xbf07_8206, 0xbf85_fff4],
        &CENTER[15..],
    ]
    .concat();
    let catalog = launch(&words).expect("unconditional invariant loop descriptors");
    let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
    let snapshot = &catalog.pixel_snapshots[key];
    assert_eq!(snapshot.samples, [[0, 8]]);
    assert_eq!(snapshot.word_count(), 12);
    assert_eq!(snapshot.loads.len(), 2);
    assert!(spv.contains(&0x400f6));
    for (index, word) in [(9, 0x0c00_0000), (12, 0xbf8c_c17f), (16, 0xbe80_0380)] {
        let original = std::mem::replace(&mut words[index], word);
        assert!(launch(&words).is_err(), "site {index}");
        words[index] = original;
    }
    words.splice(8..8, [0xbf06_8000, 0xbf85_000c]);
    assert!(launch(&words).is_err());
}

#[test]
fn structured_image_level_zero() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, 1]);
    let mut nsa = CENTER.to_vec();
    nsa[12] |= 2;
    nsa[9] = 0xc8280100;
    nsa[11] = 0xc8290101;
    nsa.insert(14, 10);
    for words in [&CENTER[..], &nsa] {
        let catalog = launch(words).expect("structured frozen LZ sample");
        let (key, (_, spv)) = catalog.entries.first_key_value().unwrap();
        let plan = &catalog.pixel_snapshots[key];
        assert_eq!(plan.samples, [[0, 8]]);
        assert_eq!(
            key.requirements,
            (3 << 30) | (1 << 19) | 8192 | 1024 | 256 | 16 | 2
        );
        let mut body = &spv[5..];
        let mut levels = Vec::new();
        let mut zeros = Vec::new();
        while !body.is_empty() {
            let (inst, rest) = body.split_at((body[0] >> 16) as usize);
            match inst[0] as u16 {
                43 if inst.len() == 4 && inst[3] == 0 => zeros.push(inst[2]),
                87 => panic!("implicit LOD instead of zero"),
                88 => {
                    assert_eq!(inst[5], 2);
                    levels.push(inst[6]);
                }
                _ => (),
            }
            body = rest;
        }
        assert_eq!(levels.len(), 1);
        assert!(zeros.contains(&levels[0]));
        let mut text = String::new();
        catalog.emit(&mut text).unwrap();
        catalog.emit_indirect(&mut text).unwrap();
        assert!(text.contains(".image_sgpr = 0, .dimension = 1, .inline_sampler = { 8u }"));
        if let Some(dir) = std::env::var_os("RELIFT_GENIMAGE_DIR") {
            let path = std::path::Path::new(&dir).join(format!("lz{}", words.len()));
            let bytes: Vec<_> = spv.iter().flat_map(|word| word.to_le_bytes()).collect();
            relift_cache::write_if_changed(&path.with_extension("spv"), &bytes).unwrap();
            relift_cache::write_if_changed(&path.with_extension("inc"), text.as_bytes()).unwrap();
        }
    }
    for (k, bits) in [
        (12, 0x1000),
        (12, 0x20000),
        (12, 0x20),
        (13, 1 << 29),
        (13, 1 << 21),
        (14, 1),
    ] {
        let mut bad = CENTER;
        bad[k] |= bits;
        assert!(launch(&bad).is_err(), "word {k} bits {bits:x}");
    }
    for register in [3, 266] {
        nsa[14] = register;
        assert!(launch(&nsa).is_err());
    }
}
