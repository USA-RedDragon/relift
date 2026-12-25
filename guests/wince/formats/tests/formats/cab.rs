use crate::common::*;
use cab::CompressionType;
use relift_wince_formats::cab::{Archive, Compression, Error};
use relift_wince_formats::is_cab;

fn with_ctype(mut bytes: Vec<u8>, bits: u16) -> Vec<u8> {
    bytes[42..44].copy_from_slice(&bits.to_le_bytes());
    bytes
}

fn payload(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i * 7 % 251) as u8).collect()
}

#[test]
fn stored_and_mszip_folders_round_trip() {
    let a = payload(100);
    let b = payload(70_000);
    let bytes = cab_with(&[
        (
            CompressionType::None,
            vec![("0Game.001", a.clone()), ("SETUP~1.000", b"s".to_vec())],
        ),
        (CompressionType::MsZip, vec![("00Data.002", b.clone())]),
    ]);
    assert!(is_cab(&bytes));
    let mut cab = Archive::open(&bytes).unwrap();
    assert_eq!(cab.folders().len(), 2);
    assert_eq!(cab.folders()[0].compression, Compression::Stored);
    assert_eq!(cab.folders()[0].members, 2);
    assert_eq!(cab.folders()[1].compression, Compression::MsZip);
    assert!(cab.folders()[1].data_blocks >= 2);
    let names: Vec<&str> = cab.members().iter().map(|m| m.name.as_str()).collect();
    assert_eq!(names, ["0Game.001", "SETUP~1.000", "00Data.002"]);
    assert_eq!(cab.members()[2].size, 70_000);
    assert_eq!(cab.members()[2].folder, 1);
    assert_eq!(cab.extract("0Game.001").unwrap(), a);
    assert_eq!(cab.extract("00Data.002").unwrap(), b);
    assert_eq!(cab.extract("SETUP~1.000").unwrap(), b"s");
}

#[test]
fn missing_members_are_named() {
    let bytes = cab_with(&[(CompressionType::None, vec![("a.001", vec![1])])]);
    let mut cab = Archive::open(&bytes).unwrap();
    assert_eq!(
        cab.extract("b.001").unwrap_err(),
        Error::NoSuchMember("b.001".into())
    );
}

#[test]
fn quantum_is_a_named_unsupported_compression() {
    let bytes = with_ctype(
        cab_with(&[(CompressionType::None, vec![("a.001", vec![1, 2, 3])])]),
        0x0F42,
    );
    let mut cab = Archive::open(&bytes).unwrap();
    assert_eq!(
        cab.folders()[0].compression,
        Compression::Quantum {
            level: 4,
            memory: 15
        }
    );
    assert_eq!(
        cab.extract("a.001").unwrap_err(),
        Error::UnsupportedCompression(Compression::Quantum {
            level: 4,
            memory: 15
        })
    );
}

#[test]
fn lzx_folders_are_listed_with_their_window() {
    let bytes = with_ctype(
        cab_with(&[(CompressionType::None, vec![("a.001", vec![9; 10])])]),
        0x1003,
    );
    let mut cab = Archive::open(&bytes).unwrap();
    assert!(cab.extract("a.001").is_err());
    assert_eq!(
        cab.folders()[0].compression,
        Compression::Lzx { window_bits: 16 }
    );
    assert_eq!(cab.folders()[0].compression.to_string(), "LZX window 2^16");
}

#[test]
fn not_a_cab_and_broken_headers_are_named_errors() {
    assert_eq!(Archive::open(b"").err().unwrap(), Error::NotCab);
    assert_eq!(Archive::open(b"MZ\x90\0").err().unwrap(), Error::NotCab);
    assert!(matches!(
        Archive::open(b"MSCF\0\0\0\0").err().unwrap(),
        Error::Malformed(_)
    ));
    let good = cab_with(&[(CompressionType::None, vec![("a.001", vec![1; 50])])]);
    assert!(matches!(
        Archive::open(&good[..good.len() / 2]).err().unwrap(),
        Error::Malformed(_)
    ));
}

#[test]
fn member_and_total_bounds_stop_zip_bombs() {
    let bytes = cab_with(&[(
        CompressionType::MsZip,
        vec![("a.001", vec![0; 200_000]), ("b.002", vec![0; 200_000])],
    )]);
    let mut small = Archive::open_with(&bytes, 100_000, 1 << 30).unwrap();
    assert_eq!(
        small.extract("a.001").unwrap_err(),
        Error::MemberTooLarge {
            name: "a.001".into(),
            size: 200_000,
            limit: 100_000
        }
    );
    assert_eq!(
        Archive::open_with(&bytes, 1 << 20, 300_000).err().unwrap(),
        Error::TotalTooLarge { limit: 300_000 }
    );
    let mut ok = Archive::open_with(&bytes, 1 << 20, 400_000).unwrap();
    assert_eq!(ok.extract("a.001").unwrap().len(), 200_000);
    assert_eq!(ok.extract("b.002").unwrap().len(), 200_000);
    assert_eq!(
        ok.extract("a.001").unwrap_err(),
        Error::TotalTooLarge { limit: 400_000 }
    );
}

#[test]
fn a_lying_member_size_is_a_named_error() {
    let bytes = cab_with(&[(CompressionType::None, vec![("a.001", vec![1; 40])])]);
    let mut bad = bytes.clone();
    let files_at = u32::from_le_bytes(bad[16..20].try_into().unwrap()) as usize;
    bad[files_at..files_at + 4].copy_from_slice(&4000u32.to_le_bytes());
    match Archive::open(&bad) {
        Err(Error::Malformed(_)) => {}
        Ok(mut cab) => {
            let err = cab.extract("a.001").unwrap_err();
            assert!(
                matches!(err, Error::ShortMember { .. } | Error::Decode(_)),
                "{err}"
            );
        }
        Err(e) => panic!("{e}"),
    }
}

#[test]
fn corrupt_compressed_data_does_not_panic() {
    let bytes = cab_with(&[(CompressionType::MsZip, vec![("a.001", payload(5000))])]);
    let n = bytes.len();
    for at in (n - 40..n).step_by(3) {
        let mut bad = bytes.clone();
        bad[at] ^= 0xFF;
        if let Ok(mut cab) = Archive::open(&bad) {
            let _ = cab.extract("a.001");
        }
    }
}
