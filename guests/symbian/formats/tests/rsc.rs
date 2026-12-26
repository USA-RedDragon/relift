//! Resource files: hand-built files in each documented layout, round trips
//! through [`RscBuilder`], SCSU decoding of compressed Unicode runs, the
//! resource id convention, the field readers and every malformed case the
//! reader names.

use relift_symbian_formats::report;
use relift_symbian_formats::rsc::{
    Kind, ReadError, Rsc, RscBuilder, RscError, UID_COMPRESSED, UID_DICTIONARY, Width, split_id,
};
use relift_symbian_formats::uid_checksum;

fn utf16(s: &str) -> Vec<u8> {
    s.encode_utf16().flat_map(u16::to_le_bytes).collect()
}

fn legacy(resources: &[&[u8]], size_bias: u16) -> Vec<u8> {
    let mut body = Vec::new();
    let mut index = Vec::new();
    for r in resources {
        index.push(4 + body.len() as u16);
        body.extend_from_slice(r);
    }
    let start = 4 + body.len() as u16;
    index.push(start);
    let mut v = Vec::new();
    v.extend_from_slice(&start.to_le_bytes());
    v.extend_from_slice(&((index.len() * 2) as u16 + size_bias).to_le_bytes());
    v.extend_from_slice(&body);
    for o in index {
        v.extend_from_slice(&o.to_le_bytes());
    }
    v
}

#[test]
fn a_legacy_unicode_file_is_read_by_its_index() {
    let mut r2 = vec![5u8, 0xab];
    r2.extend_from_slice(&utf16("Hello"));
    let bytes = legacy(&[&[1, 2, 3, 4, 5, 6, 7, 8], &r2], 1);
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(rsc.kind, Kind::Unicode);
    assert_eq!(rsc.width(), Width::Unicode);
    assert_eq!(rsc.uids, None);
    assert_eq!(rsc.count(), 2);
    assert_eq!(rsc.resource(1).unwrap(), vec![1, 2, 3, 4, 5, 6, 7, 8]);
    assert_eq!(rsc.resource(2).unwrap(), r2);
    let mut rd = rsc.reader(2).unwrap();
    assert_eq!(rd.ltext().unwrap(), "Hello");
    assert_eq!(rd.remaining(), 0);
}

#[test]
fn an_even_index_size_is_the_narrow_format() {
    let bytes = legacy(&[&[3, b'a', b'b', 0xe9]], 0);
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(rsc.kind, Kind::Narrow);
    assert_eq!(rsc.width(), Width::Narrow);
    assert_eq!(rsc.reader(1).unwrap().ltext().unwrap(), "ab\u{e9}");
}

#[test]
fn a_uid_header_is_checked_and_the_body_follows_it() {
    let inner = legacy(&[&[9, 9]], 1);
    let mut bytes = Vec::new();
    for x in [0x1000_0037u32, 0x1234, 0x0005_4321] {
        bytes.extend_from_slice(&x.to_le_bytes());
    }
    bytes.extend_from_slice(&uid_checksum(0x1000_0037, 0x1234, 0x0005_4321).to_le_bytes());
    bytes.extend_from_slice(&inner);
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(rsc.uids, Some([0x1000_0037, 0x1234, 0x0005_4321]));
    assert_eq!(rsc.resource(1).unwrap(), vec![9, 9]);
}

#[test]
fn the_builder_round_trips_every_layout() {
    for kind in [Kind::Narrow, Kind::Unicode, Kind::Compressed] {
        let mut b = RscBuilder::new(kind);
        b.uids(0x77, 0x0002_0304);
        b.push(&[0x11, 0x22]);
        b.push(&[]);
        b.push(&[0xa5; 300]);
        let bytes = b.build();
        let rsc = Rsc::parse(&bytes).unwrap();
        assert_eq!(rsc.kind, kind);
        assert_eq!(rsc.count(), 3);
        assert_eq!(rsc.resource(1).unwrap(), vec![0x11, 0x22]);
        assert_eq!(rsc.resource(2).unwrap(), Vec::<u8>::new());
        assert_eq!(rsc.resource(3).unwrap(), vec![0xa5; 300]);
    }
    let bytes = RscBuilder::new(Kind::Unicode).build();
    assert_eq!(Rsc::parse(&bytes).unwrap().count(), 0);
}

#[test]
fn a_compressed_file_carries_uids_flags_and_the_largest_size() {
    let mut b = RscBuilder::new(Kind::Compressed);
    b.uids(0, 0x0004_5678);
    b.offset_flag(true);
    b.push(&[1, 2, 3]);
    let bytes = b.build();
    assert_eq!(&bytes[0..4], &UID_COMPRESSED.to_le_bytes());
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(rsc.uids, Some([UID_COMPRESSED, 0, 0x0004_5678]));
    assert_eq!(rsc.flags, 1);
    assert_eq!(rsc.largest, 3);
    assert_eq!(rsc.offset(), Some(0x4567_8000));
}

#[test]
fn compressed_unicode_runs_are_decoded_with_scsu() {
    let mut b = RscBuilder::new(Kind::Compressed);
    b.push_runs(&[&[0x05], b"Hello"]);
    b.push_runs(&[&[], b"Ab", &[0x00, 0x00, 0x07, 0x00]]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    let mut want = vec![5u8, 0xab];
    want.extend_from_slice(&utf16("Hello"));
    assert_eq!(rsc.resource(1).unwrap(), want);
    assert_eq!(rsc.reader(1).unwrap().ltext().unwrap(), "Hello");
    let mut want2 = utf16("Ab");
    want2.extend_from_slice(&[0, 0, 7, 0]);
    assert_eq!(rsc.resource(2).unwrap(), want2);
    assert!(rsc.largest as usize >= want.len());
}

#[test]
fn a_long_run_takes_a_two_byte_length() {
    let text = "x".repeat(200);
    let mut b = RscBuilder::new(Kind::Compressed);
    b.push_runs(&[&[], text.as_bytes()]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(rsc.resource(1).unwrap(), utf16(&text));
}

fn scsu(input: &[u8]) -> Result<String, RscError> {
    let mut b = RscBuilder::new(Kind::Compressed);
    b.push_runs(&[&[], input]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    let out = rsc.resource(1)?;
    let units: Vec<u16> = out
        .chunks(2)
        .map(|c| u16::from_le_bytes([c[0], c[1]]))
        .collect();
    Ok(String::from_utf16(&units).unwrap())
}

#[test]
fn scsu_windows_quotes_and_unicode_mode_follow_uts6() {
    assert_eq!(scsu(b"A\tz\r\n").unwrap(), "A\tz\r\n");
    assert_eq!(scsu(&[0xe9]).unwrap(), "\u{e9}");
    assert_eq!(scsu(&[0x12, 0x9c, 0xbe]).unwrap(), "\u{41c}\u{43e}");
    assert_eq!(scsu(&[0x19, 0x0a, 0x81]).unwrap(), "\u{501}");
    assert_eq!(
        scsu(&[0x1a, 0x68, 0x80, 0x10, 0x80]).unwrap(),
        "\u{e000}\u{80}"
    );
    assert_eq!(scsu(&[0x1b, 0xf9, 0x80]).unwrap(), "\u{c0}");
    assert_eq!(scsu(&[0x02, 0x41]).unwrap(), "\u{c1}");
    assert_eq!(scsu(&[0x03, 0x41]).unwrap(), "\u{141}");
    assert_eq!(scsu(&[0x01, 0x85]).unwrap(), "\u{85}");
    assert_eq!(scsu(&[0x0e, 0x4e, 0x2d]).unwrap(), "\u{4e2d}");
    assert_eq!(
        scsu(&[0x0f, 0x4e, 0x2d, 0xf0, 0xe0, 0x00, 0xe0, 0x41]).unwrap(),
        "\u{4e2d}\u{e000}A"
    );
    assert_eq!(scsu(&[0x0f, 0xe9, 0x0a, 0x81]).unwrap(), "\u{501}");
    assert_eq!(scsu(&[0x0b, 0x00, 0x00, 0x80]).unwrap(), "\u{10000}");
    assert_eq!(
        scsu(&[0x0b, 0x48, 0x00, 0x80, 0x10, 0x80]).unwrap(),
        "\u{50000}\u{80}"
    );
    assert_eq!(scsu(&[0x0f, 0xf1, 0x00, 0x00, 0x81]).unwrap(), "\u{10001}");
}

#[test]
fn malformed_scsu_is_named() {
    for bad in [
        &[0x0c][..],
        &[0x18, 0x00],
        &[0x18, 0xa8],
        &[0x01],
        &[0x0e, 0x41],
        &[0x0f, 0xf2],
        &[0x0f, 0x41],
        &[0x0b, 0x08],
    ] {
        assert!(
            matches!(scsu(bad), Err(RscError::Scsu { index: 1, .. })),
            "{bad:02x?}"
        );
    }
}

#[test]
fn resource_ids_carry_the_file_offset_in_the_high_twenty_bits() {
    assert_eq!(split_id(0x00f3_b045), (0x00f3_b000, 0x45));
    assert_eq!(split_id(3), (0, 3));
    let mut sig = Vec::new();
    sig.extend_from_slice(&4u32.to_le_bytes());
    sig.extend_from_slice(&0x1234_5001u32.to_le_bytes());
    let mut b = RscBuilder::new(Kind::Unicode);
    b.push(&sig);
    b.push(&[7]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(rsc.offset(), Some(0x1234_5000));
    assert_eq!(rsc.resource_by_id(0x1234_5002).unwrap(), vec![7]);
    assert_eq!(rsc.resource_by_id(2).unwrap(), vec![7]);
    assert_eq!(
        rsc.resource_by_id(0x1234_6002),
        Err(RscError::WrongOffset {
            id: 0x1234_6002,
            offset: Some(0x1234_5000)
        })
    );
    for first in [&[1u8, 2, 3][..], &[0, 0, 0, 0, 2, 0x50, 0x34, 0x12]] {
        let mut b = RscBuilder::new(Kind::Unicode);
        b.push(first);
        let bytes = b.build();
        assert_eq!(Rsc::parse(&bytes).unwrap().offset(), None);
    }
}

#[test]
fn the_field_readers_follow_the_build_width() {
    let mut r = vec![0x7fu8];
    r.extend_from_slice(&0xbeefu16.to_le_bytes());
    r.extend_from_slice(&0xdead_beefu32.to_le_bytes());
    r.push(2);
    r.extend_from_slice(&utf16("ok"));
    r.push(3);
    r.extend_from_slice(b"abc");
    r.extend_from_slice(&utf16("tail"));
    let mut b = RscBuilder::new(Kind::Unicode);
    b.push(&r);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    let mut rd = rsc.reader(1).unwrap();
    assert_eq!(rd.byte().unwrap(), 0x7f);
    assert_eq!(rd.word().unwrap(), 0xbeef);
    assert_eq!(rd.long().unwrap(), 0xdead_beef);
    assert_eq!(rd.ltext().unwrap(), "ok");
    assert_eq!(rd.ltext8().unwrap(), b"abc".to_vec());
    assert_eq!(rd.buf().unwrap(), "tail");
    assert_eq!(rd.remaining(), 0);
    assert_eq!(
        rd.byte(),
        Err(ReadError::PastEnd {
            at: r.len(),
            need: 1
        })
    );

    let mut b = RscBuilder::new(Kind::Narrow);
    b.push(b"\x02hiabc");
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    let mut rd = rsc.reader(1).unwrap();
    assert_eq!(rd.ltext().unwrap(), "hi");
    assert_eq!(rd.buf8(), b"abc".to_vec());
}

#[test]
fn reader_errors_are_named() {
    let mut b = RscBuilder::new(Kind::Unicode);
    b.push(&[4, 0xab, b'a', 0]);
    b.push(&[1, 0xab, 0x00, 0xd8]);
    b.push(&[1, 0x41]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(
        rsc.reader(1).unwrap().ltext(),
        Err(ReadError::PastEnd { at: 2, need: 8 })
    );
    assert_eq!(
        rsc.reader(2).unwrap().ltext(),
        Err(ReadError::Utf16 { at: 2 })
    );
    assert_eq!(
        rsc.reader(3).unwrap().ltext(),
        Err(ReadError::PastEnd { at: 2, need: 2 })
    );
}

#[test]
fn an_empty_buf_after_an_odd_field_is_empty() {
    let mut b = RscBuilder::new(Kind::Unicode);
    b.push(&[9]);
    b.push(&[9, 0xab]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    for i in [1, 2] {
        let mut rd = rsc.reader(i).unwrap();
        assert_eq!(rd.byte().unwrap(), 9);
        assert_eq!(rd.buf().unwrap(), "");
    }
}

#[test]
fn a_dictionary_compressed_file_is_refused_by_name() {
    let mut bytes = Vec::new();
    for x in [UID_DICTIONARY, 0, 0] {
        bytes.extend_from_slice(&x.to_le_bytes());
    }
    bytes.extend_from_slice(&uid_checksum(UID_DICTIONARY, 0, 0).to_le_bytes());
    bytes.extend_from_slice(&[0; 8]);
    assert_eq!(Rsc::parse(&bytes), Err(RscError::Dictionary));
}

#[test]
fn malformed_files_are_named() {
    assert_eq!(Rsc::parse(&[1, 0, 2]), Err(RscError::TooShort { len: 3 }));

    let mut bytes = RscBuilder::new(Kind::Compressed).build();
    bytes[12] ^= 1;
    assert!(matches!(
        Rsc::parse(&bytes),
        Err(RscError::UidChecksum { .. })
    ));

    let mut bytes = legacy(&[&[1, 2]], 1);
    bytes[0] = 0xf0;
    assert!(matches!(Rsc::parse(&bytes), Err(RscError::Index { .. })));

    let mut bytes = legacy(&[&[1, 2]], 1);
    bytes[2] = 9;
    assert!(matches!(Rsc::parse(&bytes), Err(RscError::Index { .. })));

    let mut bytes = legacy(&[&[1, 2], &[3]], 1);
    let n = bytes.len();
    bytes[n - 4] = 0x40;
    assert!(matches!(
        Rsc::parse(&bytes),
        Err(RscError::IndexEntry { .. })
    ));

    let mut bytes = legacy(&[&[1, 2]], 1);
    let n = bytes.len();
    bytes[n - 1] = 1;
    assert!(matches!(
        Rsc::parse(&bytes),
        Err(RscError::IndexEntry { .. })
    ));

    let mut bytes = RscBuilder::new(Kind::Compressed).build();
    let n = bytes.len();
    bytes[n - 2] = 3;
    assert!(matches!(Rsc::parse(&bytes), Err(RscError::Index { .. })));

    let bytes = legacy(&[&[1, 2]], 1);
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(
        rsc.resource(0),
        Err(RscError::NoSuchResource { index: 0, count: 1 })
    );
    assert_eq!(
        rsc.resource(2),
        Err(RscError::NoSuchResource { index: 2, count: 1 })
    );
}

#[test]
fn malformed_compressed_resources_are_named() {
    let mut b = RscBuilder::new(Kind::Compressed);
    b.push_runs(&[b"abc"]);
    let mut bytes = b.build();
    let data = 16 + 3 + 1;
    assert_eq!(bytes[data], 3);
    bytes[data] = 9;
    let rsc = Rsc::parse(&bytes).unwrap();
    assert!(matches!(
        rsc.resource(1),
        Err(RscError::Run { index: 1, .. })
    ));

    let mut b = RscBuilder::new(Kind::Compressed);
    b.push_runs(&[b"abc", &[], b"d"]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    assert!(matches!(
        rsc.resource(1),
        Err(RscError::Run { index: 1, .. })
    ));

    let mut b = RscBuilder::new(Kind::Compressed);
    b.push_runs(&[&[], b"abcd"]);
    let mut bytes = b.build();
    bytes[17] = 2;
    bytes[18] = 0;
    let rsc = Rsc::parse(&bytes).unwrap();
    assert_eq!(
        rsc.resource(1),
        Err(RscError::TooLarge {
            index: 1,
            size: 8,
            largest: 2
        })
    );
}

#[test]
fn the_summaries_name_the_resources() {
    let mut b = RscBuilder::new(Kind::Compressed);
    b.uids(0, 0x0000_0abc);
    b.push(&[1, 2, 3]);
    b.push_runs(&[&[], b"hi"]);
    let bytes = b.build();
    let rsc = Rsc::parse(&bytes).unwrap();
    let text = report::rsc_text(&rsc);
    assert!(
        text.contains("resource file: Compressed, 2 resources"),
        "{text}"
    );
    assert!(text.contains("  1: 3 bytes"), "{text}");
    assert!(text.contains("  2: 4 bytes (compressed Unicode)"), "{text}");
    let json = report::rsc_json(&rsc);
    assert!(
        json.starts_with("{\"format\":\"rsc\",\"kind\":\"Compressed\""),
        "{json}"
    );
    assert!(json.contains("\"resources\":[{\"size\":3,\"unicode\":false,\"decodes\":true},{\"size\":4,\"unicode\":true,\"decodes\":true}]"), "{json}");
}
