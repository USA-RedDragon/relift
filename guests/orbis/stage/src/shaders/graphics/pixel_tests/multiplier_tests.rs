use super::catalog;

const PACKED: [u32; 15] = [
    0xbfa00001, 0xbefc0304, 0xc8080000, 0xc8090001, 0xc80c0100, 0xc80d0101, 0xc8100200, 0xc8110201,
    0xc8140300, 0xc8150301, 0x5e040702, 0x5e080b04, 0xf8001c0f, 0x0402, 0xbf810000,
];

#[test]
fn packed_center_mrt() {
    let c = catalog(&PACKED, 4, 2, 2, 4).unwrap();
    let (key, (_, spv)) = c.entries.first_key_value().unwrap();
    assert_eq!(key.requirements, 256 | 128);
    assert_eq!(spv[0], 0x07230203);
    for (at, wrong) in [
        (12, 0xf800180f),
        (13, 0x0302),
        (10, 0x5e04070a),
        (7, 0xc8110101),
    ] {
        let mut bad = PACKED;
        bad[at] = wrong;
        assert!(catalog(&bad, 4, 2, 2, 4).is_err());
    }
}
