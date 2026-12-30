use super::sampled_catalog as catalog_inputs;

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
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [11, builtin])
        );
    }
    for addr in [0xb02, 0x2f02, 0x2b02, 0x2302, 0x3f02] {
        let c = launch(addr, addr).expect("unread launch suffix");
        assert_eq!(c.entries.keys().next().unwrap().inputs, addr);
        assert!(launch(0x302, addr).is_err());
    }
    for (r, why) in [(5, "position W"), (6, "front face"), (7, "ancillary")] {
        let mut bad = p;
        bad[9] = 0x7e060300 | r;
        let c = catalog_inputs(&bad, 4, [0x3f02, 0x3f02, 2, 0xc0000, 0, 1]);
        assert!(c.is_err_and(|e| e.contains(why)));
    }
    assert!(launch(2, 0x302).is_err());
    assert!(launch(2, 2).is_err());
    assert!(launch(0x1002, 0x1002).is_err());
}

fn assert_interpolation_chain(spv: &[u32]) {
    const LOAD: u16 = 61;
    const STORE: u16 = 62;
    let mut root: Vec<_> = (0..spv[3]).collect();
    let mut accesses = Vec::new();
    let mut fmas = Vec::new();
    let mut words = &spv[5..];
    while !words.is_empty() {
        let (op, rest) = words.split_at((words[0] >> 16) as usize);
        words = rest;
        match op[0] as u16 {
            LOAD => accesses.push((op[3], LOAD, op[2])),
            STORE => accesses.push((op[1], STORE, root[op[2] as usize])),
            124 => root[op[2] as usize] = root[op[3] as usize],
            169 => root[op[2] as usize] = root[op[5] as usize],
            57 if op.len() == 5 => root[op[2] as usize] = root[op[4] as usize],
            12 if op.len() == 8 && op[4] == 50 => {
                fmas.push((op[2], root[op[6] as usize], root[op[7] as usize]));
            }
            _ => (),
        }
    }
    let [(p1, i, _), (p2, j, addend)] = fmas[..] else {
        panic!("expected a single P1/P2 pair");
    };
    let slot = |id| {
        accesses
            .iter()
            .find(|&&(_, op, v)| op == LOAD && v == id)
            .unwrap()
            .0
    };
    let dst = slot(i);
    assert_ne!(slot(j), dst);
    assert_eq!(slot(addend), dst);
    let chain: Vec<_> = accesses
        .iter()
        .copied()
        .filter(|a| a.0 == dst)
        .skip_while(|a| a.2 != i)
        .take(4)
        .collect();
    assert_eq!(
        chain,
        [
            (dst, LOAD, i),
            (dst, STORE, p1),
            (dst, LOAD, addend),
            (dst, STORE, p2)
        ]
    );
}

#[test]
fn sampled_inputs_packed_launch() {
    let launch = |p: &[u32], addr| catalog_inputs(p, 4, [addr, addr, 2, 0xc0000, 0, 1]);
    let mut p = MIXED;
    p[9] = 0x7e060304;
    let c = launch(&p, 0x702).expect("sampled live window Z");
    let (_, spv) = c.entries.values().next().unwrap();
    assert!(
        spv.windows(4)
            .any(|w| w[0] == 0x40047 && w[2..] == [11, 15])
    );
    for (addr, reg) in [(0x102, 2), (0x202, 2), (0x402, 2), (0x502, 3), (0x7f02, 8)] {
        p[8] = 0x7e060300 | reg;
        p[9] = 0xc8080000;
        let c = launch(&p, addr).expect("compact launch slot");
        let (_, spv) = c.entries.values().next().unwrap();
        let builtin = if addr == 0x7f02 { 20 } else { 15 };
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [11, builtin])
        );
    }
    for bit in [0, 1, 2, 4, 5, 6] {
        let mut p = MIXED;
        p[9] = 0x7e060280;
        let c = launch(&p, 1 << bit).expect("single sample interpolation");
        let (_, spv) = c.entries.values().next().unwrap();
        let builtin = if bit < 4 { 5286 } else { 5287 };
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [11, builtin])
        );
        assert!(
            !spv.windows(3)
                .any(|w| w[0] == 0x30047 && matches!(w[2], 16 | 17))
        );
    }
    for src in (0..12).step_by(2) {
        let mut p = MIXED;
        p[8] = 0xc8080000 | src;
        p[9] = 0x7e06030c;
        p[10] = 0xc8090001 | src;
        let all = |p: &[u32]| catalog_inputs(p, 4, [0x477, 0x477, 2, 0xc0000, 0, 0x4001]);
        if src == 2 {
            let mut alias = p;
            alias.swap(9, 10);
            let result = all(&alias).expect("last packed I read may write P1");
            assert_interpolation_chain(&result.entries.values().next().unwrap().1);
            let mut stale = alias.to_vec();
            stale.splice(10..10, [0xc8380002, 0xc8390003]);
            let clobbered = |words: &[u32]| {
                assert!(all(words).is_err_and(|e| e.contains("image center input clobbered")));
            };
            clobbered(&stale);
            p[8] = 0xc8380000 | src;
            p[9] = 0x7e1e030c;
            p[10] = 0xc8390001 | src;
            p[12] = 0x0082040e;
        }
        all(&p).expect("six packed barycentric pairs plus Z");
        assert!(
            launch(&p, 0x477)
                .err()
                .unwrap()
                .contains("BC_OPTIMIZE_DISABLE")
        );
        p[10] = (p[10] & !255) | 1 | ((src + 2) % 12);
        assert!(all(&p).is_err());
    }
    p[8] = 0xc8080000;
    p[9] = 0x7e060280;
    for addr in [0x80, 0x820, 0x8002, 0x10002, 0x402 | 8] {
        assert!(launch(&p, addr).is_err());
    }
}

#[test]
fn sampled_inputs_ancillary_fields() {
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x2002, 0x2002, 2, 0xc0000, 0, 1]);
    let mut p = MIXED.to_vec();
    p.splice(8..10, [0xd5480003, 0x02051102, 0xc8080000]);
    for (offset, width) in [(8, 1), (8, 4), (10, 2), (2, 4), (4, 2)] {
        p[9] = 258 | ((128 + offset) << 9) | ((128 + width) << 18);
        launch(&p).expect("single sample fine shading extract");
    }
    for (offset, width) in [(1, 2), (5, 2), (7, 2), (8, 5), (12, 1), (16, 1)] {
        p[9] = 258 | ((128 + offset) << 9) | ((128 + width) << 18);
        assert!(launch(&p).is_err());
    }
    p[9] = 0x02051102;
    p.insert(8, 0x7e040280);
    p[10] = 0x02050f02;
    launch(&p).expect("ordinary extract after replacement");
}

#[test]
fn sampled_inputs_coverage_draw() {
    let mut p = MIXED[..5].to_vec();
    p.extend_from_slice(&MIXED[6..8]);
    p.extend([0x7e140304, 0xd548000b, 0x02111105, 0x7e180d06]);
    p.extend_from_slice(&MIXED[11..15]);
    p.extend([0x5e10170a, 0x5e12090c]);
    p.extend_from_slice(&MIXED[17..]);
    let c = catalog_inputs(&p, 4, [0x6702, 0x6702, 2, 0xc0000, 0, 0])
        .expect("unlinked Z, SampleID and coverage");
    let (_, spv) = c.entries.values().next().unwrap();
    let builtin = |b| spv.windows(4).any(|w| w[0] == 0x40047 && w[2..] == [11, b]);
    assert!(builtin(15) && builtin(20) && builtin(23) && !builtin(5286));
    if let Some(dir) = std::env::var_os("RELIFT_INPUT_SPV") {
        let dir = std::path::Path::new(&dir);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        let bytes = spv.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<_>>();
        relift_cache::write_if_changed(&dir.join("packed.spv"), &bytes).unwrap();
        relift_cache::write_if_changed(&dir.join("packed.inc"), text.as_bytes()).unwrap();
    }
}
