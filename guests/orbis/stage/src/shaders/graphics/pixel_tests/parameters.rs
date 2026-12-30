use super::sampled_catalog as catalog_inputs;

const PREFIX: [u32; 8] = [
    0xf40c0200, 0xfa000000, 0xf4080400, 0xfa000020, 0xbf8cc07f, 0xbefc0302, 0xbe9e047e, 0xbefe0a7e,
];
const TAIL: [u32; 9] = [
    0xf0800f09, 0x00820402, 0xbf8c0000, 0xbefe041e, 0x5e100b04, 0x5e120f06, 0xf8001c0f, 0x00000908,
    0xbf810000,
];

#[test]
fn sampled_parameter_vop3_matches_vintrp() {
    let lower = |body: &[u32]| {
        let p = [&PREFIX[..], body, &TAIL].concat();
        let c = catalog_inputs(&p, 4, [2, 2, 2, 0xc0000, 0, 2])?;
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.pixel_snapshots[key].flat_params, 2);
        Ok::<_, String>(spv.clone())
    };
    let plain = lower(&[0xc8080000, 0xc80e0402, 0xc8090001]).unwrap();
    let wide = [0xd6000002, 0x20000, 0xd6020003, 0x401, 0xd6010002, 0x20200];
    assert_eq!(lower(&wide).expect("VOP3 parameter linkage"), plain);
    for (k, bit) in [
        (0, 256),
        (1, 256),
        (3, 512),
        (4, 32768),
        (5, 64),
        (5, 1 << 18),
    ] {
        let mut bad = wide;
        bad[k] ^= bit;
        assert!(lower(&bad).is_err(), "{k} {bit}");
    }
}

#[test]
fn sampled_parameter_half_pair_reuses_first() {
    let body = [
        0xc8080000, 0xc80c0400, 0xc8090001, 0xc80d0401, 0xd742000d, 0x00020002, 0xd75a400c,
        0x04360202, 0xd742000d, 0x00020102, 0xd75a000c, 0x04360302, 0x7e1c030c,
    ];
    let p = [&PREFIX[..], &body, &TAIL].concat();
    let build = |w: &[u32], mode| catalog_inputs(w, 4, [2, 2, 2, mode, 0, 3]);
    let c = build(&p, 0x2c0000).expect("packed VOP3 parameter linkage");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.packed_inputs[&key.code], 0x30);
    assert_eq!(c.arithmetic_channels[&key.code], [0x111, 0, 0, 0]);
    assert!(spv.windows(2).any(|w| w == [0x20011, 5284]));
    assert!(build(&p, 0xc0000).is_err());
    for (k, bit) in [
        (5, 1),
        (12, 256),
        (13, 512),
        (15, 64),
        (19, 256),
        (19, 1 << 18),
    ] {
        let mut bad = p.clone();
        bad[k] ^= bit;
        assert!(build(&bad, 0x2c0000).is_err(), "{k} {bit}");
    }
    let mut partial = p.clone();
    partial.insert(16, 0x7e1c030c);
    assert!(build(&partial, 0x2c0000).is_err());
    let mut overwritten = p.clone();
    overwritten.insert(14, 0x7e1a0280);
    assert!(build(&overwritten, 0x2c0000).is_err());
}

#[test]
fn sampled_parameter_boundaries() {
    for (attr, packed, channels) in [
        (7, 0xc000, [0x81111111, 0, 0, 0]),
        (8, 0x30000, [0x11111111, 8, 0, 0]),
        (15, 0xc0000000, [0x11111111, 0x81111111, 0, 0]),
        (16, 0, [0; 4]),
    ] {
        let mut p = PREFIX.to_vec();
        p.extend([0xc8080000, 0xc8090001, 0xc80c0400, 0xc80d0401]);
        for a in 2..attr {
            p.extend([0xc8100000 | a << 10, 0xc8110001 | a << 10]);
        }
        let start = p.len();
        for h in [0, 1] {
            let param = attr | 0xc0 | h << 8;
            p.extend([
                0xd742000d,
                0x20000 | param,
                0xd75a000c | h << 14,
                0x04360200 | param,
            ]);
        }
        p.extend_from_slice(&TAIL);
        let build = |words: &[u32], n| catalog_inputs(words, 4, [2, 2, 2, 0x2c0000, 0, n]);
        if attr == 16 {
            let reason = build(&p, 17)
                .err()
                .expect("unrepresentable packed attribute");
            assert!(
                reason.contains("packed parameter outside linkage"),
                "{reason}"
            );
            continue;
        }
        let c = build(&p, attr + 1).expect("packed parameter boundary");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!(c.packed_inputs[&key.code], packed);
        assert_eq!(c.arithmetic_channels[&key.code], channels);
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [30, attr])
        );
        assert!(build(&p, attr).is_err());
        for bit in [1 << 6, 1 << 8, 1 << 9, 1 << 18] {
            let mut bad = p.clone();
            bad[start + 3] ^= bit;
            assert!(build(&bad, attr + 1).is_err(), "attr={attr}, bit={bit}");
        }
    }
}
