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
#[test]
fn arithmetic_snapshot_two_center_inputs() {
    let mut words = [
        &PACKED[..2],
        &[0xf4040100, 0xfa000008, 0xbf8cc07f, 0xf4080002, 0xfa000010],
        &PACKED[2..6],
        &[0xc8100400, 0xc8110401, 0xc8140500, 0xc8150501],
        &[0xbf8cc07f, 0x10040400, 0x10060601, 0x10080802, 0x100a0a03],
        &PACKED[10..],
    ]
    .concat();
    let launch = |words: &[u32]| super::catalog_inputs(words, 4, [2, 2, 4, 0xc0000, 0, 2]);
    let c = launch(&words).expect("two center inputs and waited scalar factors");
    let (key, _) = c.entries.first_key_value().unwrap();
    assert!(key.multiplier.is_none());
    assert_eq!(c.arithmetic_channels[&key.code], [0x33, 0, 0, 0]);
    assert_eq!(c.pixel_snapshots[key].word_count(), 6);
    let mut text = String::new();
    c.emit(&mut text).unwrap();
    assert!(text.contains(".pixel_load_count = 2"));
    assert!(text.contains(".param_channels = { 51u"));
    assert!(c.emit_indirect(&mut text).unwrap().is_empty());
    println!("SCALAR_BEGIN\n{text}SCALAR_END");
    for (at, replacement) in [
        (4, 0xbf800000),
        (15, 0xbf800000),
        (11, 0xc8100800),
        (16, 0x1004040a),
        (22, 0xf800180f),
    ] {
        let original = std::mem::replace(&mut words[at], replacement);
        assert!(launch(&words).is_err(), "invalid word {at}");
        words[at] = original;
    }
}

#[test]
fn chained_multiplier() {
    let words = [
        &PACKED[..2],
        &[0xf4040100, 0xfa000008, 0xbf8cc07f, 0xf4080002, 0xfa000010],
        &PACKED[2..10],
        &[0xbf8cc07f, 0x10040400, 0x10060601, 0x10080802, 0x100a0a03],
        &PACKED[10..],
    ]
    .concat();
    let c = catalog(&words, 4, 2, 2, 4).unwrap();
    assert_eq!(c.entries.len(), 1);
    let mut rows = String::new();
    c.emit(&mut rows).unwrap();
    assert!(rows.contains(".multiplier = { 0, 8, 16 }"));
    assert_eq!(
        rows,
        include_str!("../../../../../../../runtime/guests/orbis/tests/ps_multiplier.inc")
    );
    let mut two = words.clone();
    two[1] = 0xbefc0302;
    two[2] = 0xf4041a80;
    two[5] = 0xf4080035;
    let vcc = catalog(&two, 4, 2, 2, 2).unwrap();
    assert_eq!(vcc.entries.len(), 1);
    let mut reuse = two.clone();
    reuse[7..15].copy_from_slice(&[
        0xc8100000, 0xc80c0100, 0xc8080300, 0xc8000200, 0xc8110001, 0xc80d0101, 0xc8090301,
        0xc8010201,
    ]);
    reuse[16..22].copy_from_slice(&[
        0x100c0800, 0x100e0601, 0x10100002, 0x10120403, 0x5e040f06, 0x5e081308,
    ]);
    assert_eq!(catalog(&reuse, 4, 2, 2, 2).unwrap().entries.len(), 1);
    let mut low = reuse.clone();
    low[4..16].copy_from_slice(&[
        0xc8100000, 0xc80c0100, 0xc8080300, 0xc8000200, 0xbf8cc07f, 0xf4080035, 0xfa000010,
        0xc8110001, 0xc80d0101, 0xc8090301, 0xc8010201, 0xbf8cc07f,
    ]);
    low[16..22].copy_from_slice(&[
        0x10020800, 0x10060601, 0x10040403, 0x10000002, 0x5e020701, 0x5e000500,
    ]);
    low[23] = 1;
    assert_eq!(catalog(&low, 4, 2, 2, 2).unwrap().entries.len(), 1);
    let mut late_j = low.clone();
    late_j[14..17].rotate_left(1);
    assert!(
        catalog(&late_j, 4, 2, 2, 2)
            .err()
            .unwrap()
            .contains("reads overwritten J")
    );
    let mut wrong = low.clone();
    wrong[20] = 0x5e020501;
    assert!(
        catalog(&wrong, 4, 2, 2, 2)
            .err()
            .unwrap()
            .contains("packed output provenance")
    );
    let mut late = reuse.clone();
    late.swap(7, 10);
    assert!(
        catalog(&late, 4, 2, 2, 2)
            .err()
            .unwrap()
            .contains("reads overwritten I")
    );
    let mut lost_j = reuse.clone();
    lost_j[10] |= 1 << 18;
    lost_j[14] |= 1 << 18;
    assert!(catalog(&lost_j, 4, 2, 2, 2).is_err());
    for (at, bad) in [
        (4, 0xbf800000),
        (5, 0xf4080034),
        (2, 0xf4041b00),
        (15, 0xbf800000),
    ] {
        let mut invalid = two.clone();
        invalid[at] = bad;
        assert!(catalog(&invalid, 4, 2, 2, 2).is_err());
    }
    for mode in [0xc0000, 0x2c0000] {
        for bary in [0, 1 << 24] {
            let keyed = super::catalog_bary(&two, 4, 2, 2, 2, mode, bary).unwrap();
            let (key, (_, code)) = keyed.entries.first_key_value().unwrap();
            assert_eq!(key.mode, mode);
            assert_eq!(code, &c.entries.first_key_value().unwrap().1.1);
        }
    }
    for bary in [1, 2, 1 << 31] {
        let error = super::catalog_bary(&two, 4, 2, 2, 2, 0xc0000, bary)
            .err()
            .unwrap();
        assert!(error.contains("SPI_BARYC_CNTL"));
    }
    for (at, bad) in [
        (2, 0xf4040102),
        (3, 0xfa000001),
        (4, 0xbf800000),
        (5, 0xf4080001),
        (6, 0x00000010),
        (15, 0xbf800000),
        (16, 0x10040404),
        (17, 0x10060600),
        (20, 0x5e040702 | 8),
        (23, 0x0202),
    ] {
        let mut invalid = words.clone();
        invalid[at] = bad;
        assert!(catalog(&invalid, 4, 2, 2, 4).is_err(), "{at}");
    }
}
