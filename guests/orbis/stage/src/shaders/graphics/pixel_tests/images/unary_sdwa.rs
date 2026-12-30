use super::{CENTER, capture, catalog_inputs};

/// Preserve sampled red; G = 1/abs(-4), B = log2(abs(-2)), A = ceil(abs(red)).
#[test]
fn sampled_unary_sdwa_catalog() {
    let mut code = [
        &CENTER[..5],
        &CENTER[6..8],
        &[0x7e04_0280, 0x7e06_0280],
        &CENTER[12..15],
        &[
            0x7e0a_02ff,
            0xc400_3c00,
            0x7e0a_16f9,
            0x0005_0605,
            0x7e0a_54f9,
            0x0026_0605,
            0x7e0c_02ff,
            0xc000_0000,
            0x7e0c_4ef9,
            0x0026_0606,
            0x7e0e_44f9,
            0x0026_0604,
        ],
        &CENTER[15..],
    ]
    .concat();
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x320, 0x320, 2, 0xc0000, 0, 0]);
    let c = launch(&code).expect("sampled unary SDWA catalog");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(730, spv, &text);
    code[17] |= 1 << 19;
    assert!(launch(&code).is_err());
}
