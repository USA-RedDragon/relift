use super::{CENTER, capture, catalog_inputs};

/// A positive red texel rounds up to one; expand -1/8, take its
/// magnitude and multiply by that one with SDWA x2. Export RG as a
/// computed pair and BA as a literal pair of binary16 ones.
#[test]
fn sampled_loop_forms_amd() {
    let mut code = [
        &CENTER[..5],
        &[0xbe80_047e, 0xbefe_0a7e, 0x7e04_0280, 0x7e06_0280],
        &CENTER[12..15],
        &[
            0x7e0a_4504,
            0x7e0c_16ff,
            0xb000,
            0x100a_0af9,
            0x0626_4606,
            0xbefe_0400,
            0x5e10_0b04,
            0x7e12_02ff,
            0x3c00_3c00,
        ],
        &CENTER[18..],
    ]
    .concat();
    let launch = |p: &[u32]| catalog_inputs(p, 4, [0x320, 0x320, 2, 0xc0000, 0, 0]);
    let c = launch(&code).expect("typed SDWA with retired user mask and packed BA");
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(c.pixel_snapshots[key].samples, [[0, 8]]);
    assert_eq!(c.arithmetic_channels[&key.code], [0; 4]);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    c.emit_indirect(&mut text).unwrap();
    capture(227, spv, &text);
    let mut reserved = code.clone();
    reserved[16] |= 3 << 11;
    assert!(launch(&reserved).is_err());
    code[16] ^= 8;
    assert!(launch(&code).is_err());
}
