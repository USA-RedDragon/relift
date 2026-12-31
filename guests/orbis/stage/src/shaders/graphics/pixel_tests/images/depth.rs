use super::super::catalog_inputs_full;
use super::{CENTER, capture};

#[test]
fn sampled_mrtz_survivor_tail() {
    let launch = |tail: &[u32], color, z| {
        let p = [
            &CENTER[..5],
            &CENTER[6..8],
            &CENTER[12..18],
            &[0x7e1402ff, 0x3e800000],
            tail,
            &[0xbf810000],
        ]
        .concat();
        catalog_inputs_full(&p, color, [0x302, 0x302, 2, 0xc0000, 0, 0], 0x1b8, z)
    };
    for (index, color, tail) in [
        (0, 4, &[0xf8000081, 10, 0xf8001c0f, 0x908][..]),
        (1, 0, &[0xf8001881, 10]),
        (7, 4, &[0xf8000081, 4, 0xf8001c0f, 0x908]),
        (2, 4, &[0xf800140f, 0x908, 0xf8000881, 10]),
        (3, 9, &[0xf8000081, 10, 0xf800180f, 0x07060504]),
        (
            4,
            0x44,
            &[0xf800140f, 0x908, 0xf8000081, 10, 0xf8000c1f, 0x908],
        ),
    ] {
        let c = launch(tail, color, 1).expect("sampled MRTZ with late depth");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!((key.depth_format, key.colour), (1, color));
        assert!(
            spv.windows(4)
                .any(|w| w[0] == 0x40047 && w[2..] == [11, 22])
        );
        assert!(spv.windows(3).any(|w| w[0] == 0x30010 && w[2] == 12));
        assert!(!spv.windows(3).any(|w| w[0] == 0x30010 && w[2] == 9));
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert_eq!(text.contains(".unit_depth_samples = true"), index == 7);
        capture(1900 + index, spv, &text);
    }
    for (tail, color, z, reason) in [
        (&[0xf8001881, 10][..], 0, 0, "MRTZ format"),
        (&[0xf8001883, 10], 0, 2, "stencil export"),
        (&[0xf8001885, 10], 0, 9, "sample mask"),
        (&[0xf8001881, 2], 0, 1, "unbounded MRTZ"),
        (&[0xf8001c0f, 0x908], 4, 1, "MRTZ format"),
        (&[0xf8001081, 10, 0xf8000c0f, 0x908], 4, 1, "MRTZ order"),
        (&[0xf8001081, 10, 0xf8000881, 10], 0, 1, "MRTZ repeated"),
    ] {
        let e = launch(tail, color, z).err().expect("invalid MRTZ");
        assert!(e.contains(reason), "{reason}: {e}");
    }
}

#[test]
fn sampled_mrtz_mixed_refusals() {
    for (depth, source, reason) in [
        (0xf8000083, 10, "MRTZ stencil export"),
        (0xf8000085, 10, "MRTZ sample mask"),
        (0xf8000081, 2, "unbounded MRTZ depth"),
        (0xf8000481, 10, "MRTZ requires uncompressed 32_R"),
    ] {
        let words = [
            &CENTER[..5],
            &CENTER[6..8],
            &CENTER[12..18],
            &[0x7e1402ff, 0x3e800000, depth, source],
            &CENTER[18..],
        ]
        .concat();
        let error = catalog_inputs_full(&words, 4, [0x302, 0x302, 2, 0xc0000, 0, 0], 0x1b8, 1)
            .err()
            .expect("mixed MRTZ must refuse");
        assert!(error.contains(reason), "{reason}: {error}");
    }
}

#[test]
fn sampled_mrtz_retirement() {
    let words = [
        &CENTER[..8],
        &[0x7c0804ff, 0x41700000, 0x8a9e6a1e],
        &CENTER[8..15],
        &[
            0x7e1402f0, 0x8a9e6a1e, 0xbf840004, 0xbefe041e, 0xf8001881, 10, 0xbf810000,
        ],
        &[0xbefe0480, 0xf8001880, 0, 0xbf810000],
    ]
    .concat();
    let launch = |p: &[u32]| catalog_inputs_full(p, 0, [0x302, 0x302, 2, 0xc0000, 0, 1], 0x1b8, 1);
    let c = launch(&words).expect("sampled depth with empty EXEC exit");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_ne!(key.requirements & 16384, 0);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(1905, spv, &text);
    let mixed = [
        &CENTER[..5],
        &CENTER[6..8],
        &[0x7c0804ff, 0x41700000, 0x8a9e6a1e],
        &CENTER[12..18],
        &[0x7e1402ff, 0x3e800000, 0xf8000081, 10],
        &CENTER[18..],
    ]
    .concat();
    let c = catalog_inputs_full(&mixed, 4, [0x302, 0x302, 2, 0xc0000, 0, 0], 0x1b8, 1)
        .expect("unlinked MRTZ discard before implicit sample");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_ne!(key.requirements & 16384, 0);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(1906, spv, &text);
    let mut bad = words;
    bad[20] = 0xbf840005;
    assert!(launch(&bad).is_err());
}

#[test]
fn sampled_depth_range_reduction() {
    for (id, pair, triple) in [
        (1910, 0x1e14_0b04, 0xd551_000a),
        (1911, 0x2014_0b04, 0xd554_000a),
    ] {
        let launch = |inner: &[u32], outer, last| {
            let words = [
                &CENTER[..5],
                &[0xf11c_0108, CENTER[13], CENTER[14]],
                inner,
                &[
                    outer,
                    last,
                    0x7e08_030a,
                    0x7e0a_0280,
                    0x7e0c_0280,
                    0x7e0e_02f2,
                    CENTER[16],
                    CENTER[17],
                    0xf800_0081,
                    10,
                ],
                &CENTER[18..],
            ]
            .concat();
            catalog_inputs_full(&words, 4, [0x302, 0x302, 2, 0xc0000, 0, 0], 0x1b8, 1)
        };
        let c = launch(&[pair], triple, 0x042a_0f06).expect("bounded gather reduction");
        let (key, (_, spv)) = c.entries.first_key_value().unwrap();
        assert_eq!((key.depth_format, key.colour), (1, 4));
        assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
        assert!(c.pixel_snapshots[key].unit_depth_samples);
        let mut text = String::new();
        c.emit(&mut text).unwrap();
        c.emit_indirect(&mut text).unwrap();
        assert!(text.contains(".unit_depth_samples = true"));
        capture(id, spv, &text);
        let sdwa = [pair & !511 | 249, 0x0606_0604];
        for (inner, outer, last) in [
            (&[pair][..], triple, 0x042a_0f02),
            (&[pair], triple, 0x242a_0f06),
            (&[pair], triple, 0x0c2a_0f06),
            (&[pair], triple | 0x100, 0x042a_0f06),
            (&sdwa, triple, 0x042a_0f06),
        ] {
            let error = launch(inner, outer, last)
                .err()
                .expect("unproved input or modifier");
            assert!(error.contains("unbounded MRTZ depth"), "{error}");
        }
    }
}

#[test]
fn sampled_depth_range_arithmetic() {
    let launch = |alu: &[u32], mode, position: bool| {
        let inputs = if position { 0x702 } else { 0x302 };
        let save = if position { &[0x7e14_0304][..] } else { &[] };
        let words = [
            &CENTER[..5],
            &CENTER[6..8],
            save,
            &CENTER[12..15],
            alu,
            &CENTER[15..18],
            &[0xf800_0081, 10],
            &CENTER[18..],
        ]
        .concat();
        catalog_inputs_full(&words, 4, [inputs, inputs, 2, mode, 0, 0], 0x1b8, 1)
    };
    for (alu, mode, position, sampled) in [
        (&[0x1014_0b04][..], 0xc0000, false, true),
        (&[0x1014_14f0], 0xc0000, true, false),
        (
            &[0x7e14_02ff, 0x7fc0_0001, 0xd541_800a, 0x0201_e50a],
            0x2c0000,
            false,
            false,
        ),
        (
            &[0x7e14_02ff, 0x8000_0000, 0x2014_1480, 0x1e14_14f2],
            0xc0000,
            false,
            false,
        ),
        (
            &[0x7e14_02ff, 0x7fc0_0001, 0x1e14_14f2, 0x2014_1480],
            0xc0000,
            false,
            false,
        ),
    ] {
        let c = launch(alu, mode, position).expect("proved depth expression");
        let key = c.entries.first_key_value().unwrap().0;
        assert_eq!(c.pixel_snapshots[key].unit_depth_samples, sampled);
    }
    for bits in [0x7fc0_0001, 0x8000_0000, 0x8000_0001, 0x3f80_0001] {
        let error = launch(&[0x7e14_02ff, bits, 0x1014_1504], 0xc0000, false)
            .err()
            .expect("unproved product");
        assert!(error.contains("unbounded MRTZ depth"), "{error}");
    }
    for alu in [
        &[0x7e14_02ff, 0x7fc0_0001, 0xd541_800a, 0x0201_e50a][..],
        &[0x7e14_02ff, 0x3f80_0001, 0x2014_1480],
        &[0x7e14_02ff, 0x8000_0000, 0x1e14_14f2],
    ] {
        let error = launch(alu, 0xc0000, false).err().expect("incomplete clamp");
        assert!(error.contains("unbounded MRTZ depth"), "{error}");
    }
}
