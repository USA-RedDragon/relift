use relift_ios_formats::{Dictionary, Error, Value, read_plist};

fn sample() -> Value {
    let mut inner = Dictionary::new();
    inner.insert("n".into(), Value::Integer((-7i64).into()));
    inner.insert("r".into(), Value::Real(1.5));
    inner.insert("b".into(), Value::Boolean(true));
    inner.insert("d".into(), Value::Data(vec![1, 2, 3]));
    inner.insert(
        "u".into(),
        Value::String("h\u{e9}llo \u{4e16}\u{754c}".into()),
    );
    let mut top = Dictionary::new();
    top.insert("inner".into(), Value::Dictionary(inner));
    top.insert(
        "list".into(),
        Value::Array(vec![Value::String("a".into()), Value::Integer(2.into())]),
    );
    Value::Dictionary(top)
}

#[test]
fn binary_round_trip_keeps_every_type_and_utf16() {
    let mut out = Vec::new();
    sample().to_writer_binary(&mut out).unwrap();
    assert!(out.starts_with(b"bplist00"));
    assert_eq!(read_plist(&out).unwrap(), sample());
}

#[test]
fn xml_round_trip_keeps_nested_dictionaries() {
    let mut out = Vec::new();
    sample().to_writer_xml(&mut out).unwrap();
    assert!(out.starts_with(b"<?xml"));
    assert_eq!(read_plist(&out).unwrap(), sample());
}

#[test]
fn truncated_binary_plists_are_errors_at_every_length() {
    let mut out = Vec::new();
    sample().to_writer_binary(&mut out).unwrap();
    for n in 0..out.len() {
        assert!(matches!(read_plist(&out[..n]), Err(Error::Plist(_))), "{n}");
    }
}

#[test]
fn a_self_referencing_array_is_an_error() {
    let mut b = b"bplist00".to_vec();
    b.extend([0xa1, 0x00]);
    b.push(8);
    b.extend([0; 6]);
    b.extend([1, 1]);
    b.extend(1u64.to_be_bytes());
    b.extend(0u64.to_be_bytes());
    b.extend(10u64.to_be_bytes());
    assert!(matches!(read_plist(&b), Err(Error::Plist(_))));
}

#[test]
fn garbage_and_bad_xml_are_errors() {
    assert!(read_plist(b"").is_err());
    assert!(read_plist(b"not a plist").is_err());
    assert!(read_plist(b"<?xml version=\"1.0\"?><plist><dict><key>a</key></plist>").is_err());
}
