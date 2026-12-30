use super::catalog_inputs;

#[test]
fn position_quad_fp16() {
    let words = [
        0xbe88047e, 0xbefe0a7e, 0x7e0802fa, 0xff080002, 0x080a08fa, 0xff085502, 0x080c08fa,
        0xff08aa03, 0xbefe0408, 0x5e0e0d05, 0x5e100704, 0xf8001c0f, 0x0807, 0xbf810000,
    ];
    let build =
        |w: &[u32], ena, control| catalog_inputs(w, 4, [ena, 0x302, 4, 0xc0000, 1 << 24, control]);
    let c = build(&words, 0x302, 0).unwrap();
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 2048 | 1);
    assert_eq!(key.inputs, 0x302);
    assert_eq!(
        spv.windows(4)
            .filter(|w| w[0] == 0x40047 && w[2..] == [11, 15])
            .count(),
        1
    );
    assert!(build(&words, 2, 0).is_err());
    assert!(build(&words, 0x302, 0x8000).is_err());
    for (k, w) in [
        (1, 0xbf800000),
        (3, 0xff080000),
        (3, 0xff080004),
        (8, 0xbefe040a),
        (9, 0x5e0e0d09),
        (11, 0xf800180f),
        (12, 0x0407),
    ] {
        let mut bad = words;
        bad[k] = w;
        assert!(build(&bad, 0x302, 0).is_err());
    }
}
