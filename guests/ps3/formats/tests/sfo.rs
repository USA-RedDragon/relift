use relift_ps3_formats::Error;
use relift_ps3_formats::sfo::{Sfo, Value};

fn sample() -> Sfo {
    Sfo {
        entries: vec![
            ("ATTRIBUTE".into(), Value::Int(0x20)),
            ("TITLE".into(), Value::Text("Hello SPU".into())),
            ("TITLE_ID".into(), Value::Text("TEST00001".into())),
        ],
    }
}

#[test]
fn a_written_table_reads_back_with_its_text_and_integers() {
    let bytes = sample().to_bytes();
    assert_eq!(&bytes[..4], b"\0PSF");
    let sfo = Sfo::parse(&bytes).expect("parses");
    assert_eq!(sfo, sample());
    assert_eq!(sfo.text("TITLE"), Some("Hello SPU"));
    assert_eq!(sfo.text("TITLE_ID"), Some("TEST00001"));
    assert_eq!(sfo.get("ATTRIBUTE"), Some(&Value::Int(0x20)));
    assert_eq!(sfo.text("ATTRIBUTE"), None);
    assert_eq!(sfo.get("APP_VER"), None);
}

#[test]
fn a_text_value_without_terminator_reads_to_its_length() {
    let mut bytes = sample().to_bytes();
    let entry = 20 + 16;
    bytes[entry + 2..entry + 4].copy_from_slice(&0x0004u16.to_le_bytes());
    bytes[entry + 4..entry + 8].copy_from_slice(&5u32.to_le_bytes());
    assert_eq!(Sfo::parse(&bytes).unwrap().text("TITLE"), Some("Hello"));
}

#[test]
fn malformed_tables_are_refused_by_what_is_wrong() {
    assert!(matches!(Sfo::parse(b"\x7fELF"), Err(Error::Sfo(_))));
    let bytes = sample().to_bytes();
    let err = Sfo::parse(&bytes[..bytes.len() - 8]).unwrap_err();
    assert!(err.to_string().contains("TITLE_ID"), "{err}");
    let mut odd = bytes.clone();
    odd[22..24].copy_from_slice(&0x0999u16.to_le_bytes());
    assert!(Sfo::parse(&odd).unwrap_err().to_string().contains("0x0999"));
    assert!(
        Sfo::parse(&bytes[..30])
            .unwrap_err()
            .to_string()
            .contains("truncated")
    );
}
