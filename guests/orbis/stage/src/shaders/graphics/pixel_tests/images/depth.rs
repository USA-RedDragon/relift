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
