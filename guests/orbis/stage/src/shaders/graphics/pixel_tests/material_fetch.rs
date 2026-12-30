use super::{images::CENTER, sampled_catalog};

#[test]
fn material_fetch_without_parameters() {
    let mut code = CENTER[..2].to_vec();
    code.extend([0xbf8cc07f, 0xbe9e047e, 0xbefe0a7e, 0x7e040280, 0x7e060280]);
    code.extend([0xf0000f08, 0x00020402]);
    code.extend_from_slice(&CENTER[14..]);
    let launch =
        |p: &[u32], addr, control| sampled_catalog(p, 4, [addr, addr, 2, 0xc0000, 0, control]);
    let c = launch(&code, 0x302, 0).expect("unlinked position launch with 2D fetch");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, (3 << 30) | 8192 | 1024 | 16 | 2);
    assert_eq!(c.arithmetic_channels[&key.code], [0; 4]);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, u32::MAX]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".dimension = 1, .inline_sampler = { 4294967295u }"));
    if let Some(dir) = std::env::var_os("RELIFT_MATERIAL_FETCH") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("fetch.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("fetch.inc"), text.as_bytes()).unwrap();
    }
    launch(&code, 2, 0).expect("unlinked center 2D fetch");
    assert!(launch(&code, 0x302, 1).is_err());
    assert!(launch(&code, 0x302, 0x8000).is_err());
    let mut array = code.clone();
    array[7] |= 0x20;
    let why = launch(&array, 0x302, 0).err().expect("undefined layer");
    assert!(why.contains("image undefined helper input"), "{why}");
    array.insert(7, 0x7e08_0280);
    let guarded = launch(&array, 0x302, 0).expect("defined array layer");
    assert!(super::sampled_opcode(&guarded, 95));
    for (k, mask) in [(8, 1 << 21), (9, 1)] {
        let mut bad = code.clone();
        bad[k] |= mask;
        assert!(launch(&bad, 0x302, 0).is_err(), "word {k}");
    }
}
