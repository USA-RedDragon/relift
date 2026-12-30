use super::{images::CENTER, sampled_catalog as catalog_inputs};

#[test]
fn sampled_inputs_zero_parameters() {
    let mut p = CENTER.to_vec();
    p.drain(8..12);
    p.remove(5);
    let launch = |p: &[u32], addr, count| catalog_inputs(p, 4, [addr, addr, 2, 0xc0000, 0, count]);
    let c = launch(&p, 0x302, 0).expect("position sample without parameters");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, (3 << 30) | 8192 | 1024 | 16 | 2);
    assert_eq!(c.arithmetic_channels[&key.code], [0; 4]);
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let builtin = |b| spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [11, b]);
    assert!(builtin(15));
    assert!(!builtin(5286));
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".param_channels = { 0u, 0u, 0u, 0u }"));
    if let Some(dir) = std::env::var_os("RELIFT_INPUT_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("unlinked.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("unlinked.inc"), text.as_bytes()).unwrap();
    }
    assert!(launch(&CENTER, 0x302, 0).is_err());
    assert!(launch(&p, 0x302, 1).is_err());
    assert!(launch(&p, 0x302, 32).is_err());
    assert!(launch(&p, 2, 0).is_err());
    p.splice(7..7, [0x7e040280, 0x7e060280]);
    launch(&p, 2, 0).expect("constant sample without parameters");
}
