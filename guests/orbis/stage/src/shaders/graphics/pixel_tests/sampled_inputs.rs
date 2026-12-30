use super::catalog_inputs;

const MIXED: [u32; 20] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbefc0302, 0xbe9e047e, 0xbefe0a7e,
    0xc8080000, 0xc80e0402, 0xc8090001, 0xf0800f09, 0x00820402, 0xbf8c0000, 0xbefe041e, 0x5e100b04,
    0x5e120f06, 0xf8001c0f, 0x00000908, 0xbf810000,
];

#[test]
fn sampled_inputs_link_flat_and_center() {
    let launch = |p: &[u32], n| catalog_inputs(p, 4, [2, 2, 2, 0xc0000, 0, n]);
    let c = launch(&MIXED, 2).expect("sampled PARAM0 center and PARAM1 flat");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.arithmetic_channels[&key.code], [0x11, 0, 0, 0]);
    assert_eq!(c.pixel_snapshots[key].flat_params, 2);
    assert_eq!(key.requirements & (31 << 19 | 1 << 17), 2 << 19 | 1 << 17);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(text.contains(".flat_params = 2u"));
    for loc in [0, 1] {
        let var = spv
            .windows(4)
            .find(|w| {
                w[0] == 0x40047
                    && w[2..] == [30, loc]
                    && (loc != 0 || spv.windows(3).any(|d| d == [0x30047, w[1], 5285]))
            })
            .unwrap()[1];
        assert_eq!(spv.windows(3).any(|w| w == [0x30047, var, 14]), loc == 1);
    }
    let mut smooth = MIXED.to_vec();
    smooth.splice(9..10, [0xc80c0400, 0xc80d0401]);
    let c = launch(&smooth, 2).expect("two smooth sample inputs");
    let key = c.entries.keys().next().unwrap();
    assert_eq!(c.pixel_snapshots[key].flat_params, 0);
    for n in [0, 1, 3, 9, 0x42, 0x8002] {
        assert!(launch(&MIXED, n).is_err());
    }
    for (k, word) in [(9, 0xc80e0002), (9, 0xc80e0401), (10, 0xc8090101)] {
        let mut bad = MIXED;
        bad[k] = word;
        assert!(launch(&bad, 2).is_err());
    }
}

#[test]
fn sampled_inputs_draw() {
    let mut p = MIXED;
    p[15] = 0x5e100702;
    p[16] = 0x5e120f04;
    let c = catalog_inputs(&p, 4, [2, 2, 2, 0xc0000, 0, 2]).expect("mixed draw");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    assert!(text.contains(".flat_params = 2u"));
    if let Some(dir) = std::env::var_os("RELIFT_INPUT_SPV") {
        let dir = std::path::Path::new(&dir);
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("mixed.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("mixed.inc"), text.as_bytes()).unwrap();
    }
}

#[test]
fn sampled_inputs_dense_locations() {
    for count in [1, 2, 8, 12, 31] {
        let mut p = MIXED[..8].to_vec();
        p.extend([0xc8080000, 0xc8090001]);
        let y = if count == 1 { 1 << 8 } else { 1 << 10 };
        p.extend([0xc80c0000 | y, 0xc80d0001 | y]);
        for a in 2..count {
            p.extend([0xc8100000 | a << 10, 0xc8110001 | a << 10, 0x06060704]);
        }
        p.extend_from_slice(&MIXED[11..]);
        let c = catalog_inputs(&p, 4, [2, 2, 2, 0xc0000, 0, count]).expect("dense sample inputs");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        let flags = match count {
            1 => 0,
            2 => 1 << 17,
            _ => 1 << 17 | (count - 1) << 24,
        };
        let base = (3 << 30) | 8192 | 1024 | 256 | 16 | 2;
        assert_eq!(key.requirements, base | flags | count << 19);
        let channels = match count {
            1 => [3, 0, 0, 0],
            2 => [0x11, 0, 0, 0],
            8 => [0x11111111, 0, 0, 0],
            12 => [0x11111111, 0x1111, 0, 0],
            _ => [0x11111111, 0x11111111, 0x11111111, 0x1111111],
        };
        assert_eq!(c.arithmetic_channels[&key.code], channels);
        for a in 0..count {
            assert!(spv.windows(4).any(|w| {
                w[0] == 0x40047
                    && w[2..] == [30, a]
                    && spv.windows(3).any(|d| d == [0x30047, w[1], 5285])
            }));
        }
    }
}

#[test]
fn sampled_inputs_center_and_position() {
    let mut p = MIXED;
    p[9] = 0x7e060303;
    let launch = |ena, addr| catalog_inputs(&p, 4, [ena, addr, 2, 0xc0000, 0, 1]);
    let c = launch(0x302, 0x302).expect("sampled center and position Y");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.inputs, 0x302);
    for builtin in [15, 5286] {
        assert!(spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [11, builtin]));
    }
    for addr in [0xb02, 0x2f02, 0x2b02, 0x2302, 0x3f02] {
        let c = launch(addr, addr).expect("unread launch suffix");
        assert_eq!(c.entries.keys().next().unwrap().inputs, addr);
        assert!(launch(0x302, addr).is_err());
    }
    for (r, why) in [(4, "position Z"), (5, "position W"), (6, "front face"), (7, "ancillary")] {
        let mut bad = p;
        bad[9] = 0x7e060300 | r;
        let c = catalog_inputs(&bad, 4, [0x3f02, 0x3f02, 2, 0xc0000, 0, 1]);
        assert!(c.is_err_and(|e| e.contains(why)));
    }
    assert!(launch(2, 0x302).is_err());
    assert!(launch(2, 2).is_err());
    for (addr, why) in [(6, "centroid"), (3, "sample input"), (0x1002, "front face")] {
        assert!(launch(addr, addr).is_err_and(|e| e.contains(why)));
    }
}
