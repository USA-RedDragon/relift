use relift_nds_formats::tlf::discover;
use std::collections::BTreeMap;

#[test]
fn embedded_tlf_uses_word_addresses_but_byte_offsets_and_excludes_data() {
    let tlf = b"TLF0\0\x02\0\0\0\0\x04\0\0\0\0\0\x20\0\0\0\0\0\x02\0\x01\0\0\0\x24\0\0\0\x80\x04\xc2\x6d\xff\xff";
    assert_eq!(
        discover(tlf),
        Some(BTreeMap::from([(0, 0x0480), (1, 0x6dc2)]))
    );
    for end in 0..tlf.len() {
        assert!(discover(&tlf[..end]).is_none());
    }
    for (i, v) in [
        (4, 1),
        (5, 255),
        (8, 255),
        (10, 3),
        (12, 2),
        (16, 0),
        (19, 255),
        (24, 0),
    ] {
        let mut damaged = tlf.to_vec();
        damaged[i] = v;
        assert!(discover(&damaged).is_none(), "{i}");
    }
}

#[test]
fn a_header_inside_unrelated_bytes_is_not_a_resource() {
    let stray = b"otherTLF0\0\x01\0\0\0\0\x02\0\0\0\0\0\x14\0\0\0\xf0\x57";
    assert!(discover(stray).is_none());
}
